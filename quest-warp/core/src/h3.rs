// The bare minimum of HTTP/3 (RFC 9114) and QPACK (RFC 9204) for a CONNECT: frames, integers and the :status of the
// response. No dynamic table is offered, so the server can only use the static one or literals.

pub const DATA: u64 = 0;
pub const HEADERS: u64 = 1;

/// Control stream with an empty SETTINGS: the defaults are enough for CONNECT.
pub const CONTROL_PREFACE: [u8; 3] = [0x00, 0x04, 0x00];

/// QUIC variable-length integer (RFC 9000, 16).
pub fn write_varint(target: &mut Vec<u8>, value: u64) {
    match value {
        0..=0x3f => target.push(value as u8),
        0x40..=0x3fff => target.extend_from_slice(&(0x4000 | value as u16).to_be_bytes()),
        0x4000..=0x3fff_ffff => target.extend_from_slice(&(0x8000_0000 | value as u32).to_be_bytes()),
        _ => target.extend_from_slice(&(0xc000_0000_0000_0000 | value).to_be_bytes()),
    }
}

/// Integer with an N-bit prefix (RFC 7541, 5.1).
fn write_integer(block: &mut Vec<u8>, pattern: u8, prefix: u32, value: usize) {
    let mask = (1usize << prefix) - 1;
    if value < mask {
        block.push(pattern | value as u8);
        return;
    }
    block.push(pattern | mask as u8);
    let mut rest = value - mask;
    while rest >= 128 {
        block.push((rest % 128 + 128) as u8);
        rest >>= 7;
    }
    block.push(rest as u8);
}

fn read_integer(block: &[u8], offset: &mut usize, prefix: u32) -> Option<usize> {
    let mask = (1usize << prefix) - 1;
    let mut value = *block.get(*offset)? as usize & mask;
    *offset += 1;
    if value < mask {
        return Some(value);
    }
    for shift in (0..=21).step_by(7) {
        let next = *block.get(*offset)?;
        *offset += 1;
        value += ((next & 0x7f) as usize) << shift;
        if next & 0x80 == 0 {
            return Some(value);
        }
    }
    None
}

/// HEADERS frame with ":method CONNECT" (static 15) and ":authority" (static name 0, literal value).
pub fn connect_request(authority: &str) -> Vec<u8> {
    let mut block = vec![0x00, 0x00, 0xcf, 0x50];
    write_integer(&mut block, 0, 7, authority.len());
    block.extend_from_slice(authority.as_bytes());

    let mut frame = Vec::with_capacity(block.len() + 4);
    write_varint(&mut frame, HEADERS);
    write_varint(&mut frame, block.len() as u64);
    frame.extend_from_slice(&block);
    frame
}

/// Header of a DATA frame of `length` bytes.
pub fn data_header(target: &mut Vec<u8>, length: usize) {
    write_varint(target, DATA);
    write_varint(target, length as u64);
}

/// The status code of a header block, or 0 if it is not understood.
pub fn read_status(block: &[u8]) -> u16 {
    let mut offset = 0;
    // Required Insert Count and Delta Base.
    if read_integer(block, &mut offset, 8).is_none() || read_integer(block, &mut offset, 7).is_none() {
        return 0;
    }
    let Some(&first) = block.get(offset) else { return 0 };
    // :status is the first field of a response: indexed, or a literal whose name comes from the static table.
    if first & 0xc0 == 0xc0 {
        return read_integer(block, &mut offset, 6).map_or(0, static_status);
    }
    if first & 0xd0 != 0x50 {
        return 0;
    }
    let Some(name) = read_integer(block, &mut offset, 4) else { return 0 };
    let Some(&flags) = block.get(offset) else { return 0 };
    if static_status(name) == 0 {
        return 0;
    }
    let Some(length) = read_integer(block, &mut offset, 7) else { return 0 };
    block.get(offset..offset + length).map_or(0, |value| parse_status(value, flags & 0x80 != 0))
}

// RFC 9204, appendix A: the :status entries.
fn static_status(index: usize) -> u16 {
    match index {
        24 => 103,
        25 => 200,
        26 => 304,
        27 => 404,
        28 => 503,
        63 => 100,
        64 => 204,
        65 => 206,
        66 => 302,
        67 => 400,
        68 => 403,
        69 => 421,
        70 => 425,
        71 => 500,
        _ => 0,
    }
}

// Status codes are digits; they can come in plain text or with the Huffman code of RFC 7541.
fn parse_status(value: &[u8], huffman: bool) -> u16 {
    if !huffman {
        return std::str::from_utf8(value).ok().and_then(|text| text.parse().ok()).unwrap_or(0);
    }
    let (mut status, mut bits, mut count) = (0u32, 0u32, 0u32);
    for byte in value {
        for bit in (0..8).rev() {
            bits = (bits << 1) | u32::from((byte >> bit) & 1);
            count += 1;
            // Appendix B: 0, 1 and 2 take 5 bits (00000-00010); 3 to 9 take 6 bits (011001-011111).
            let digit = match (count, bits) {
                (5, 0..=2) => bits,
                (6, 0x19..=0x1f) => bits - 0x19 + 3,
                _ if count > 6 => return status as u16, // What is left is the final padding.
                _ => continue,
            };
            status = status * 10 + digit;
            if status > 999 {
                return 0;
            }
            (bits, count) = (0, 0);
        }
    }
    status as u16
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn request_matches_the_reference_bytes() {
        assert_eq!(connect_request("1.2.3.4:443"), [&[1u8, 16, 0, 0, 0xcf, 0x50, 11][..], b"1.2.3.4:443"].concat());
    }

    #[test]
    fn long_authority_uses_prefix_integer() {
        let mut block = Vec::new();
        write_integer(&mut block, 0, 7, 200);
        assert_eq!(block, [127, 73]);
        let mut offset = 0;
        assert_eq!(read_integer(&block, &mut offset, 7), Some(200));
    }

    #[test]
    fn varints_follow_rfc_9000() {
        let mut out = Vec::new();
        write_varint(&mut out, 37);
        write_varint(&mut out, 15293);
        write_varint(&mut out, 494_878_333);
        assert_eq!(out, [0x25, 0x7b, 0xbd, 0x9d, 0x7f, 0x3e, 0x7d]);
    }

    #[test]
    fn status_indexed_literal_and_huffman() {
        assert_eq!(read_status(&[0, 0, 0xc0 | 25]), 200);
        assert_eq!(read_status(&[0, 0, 0xff, 68 - 63]), 403);
        assert_eq!(read_status(&[0, 0, 0x5f, 25 - 15, 3, b'5', b'0', b'2']), 502);
        // "502" in Huffman: 011011 00000 00010 = 16 bits.
        assert_eq!(read_status(&[0, 0, 0x5f, 10, 0x82, 0x6c, 0x02]), 502);
        assert_eq!(read_status(&[]), 0);
        assert_eq!(read_status(&[0, 0]), 0);
        assert_eq!(read_status(&[0, 0, 0x5f, 10, 9, b'2']), 0);
    }
}
