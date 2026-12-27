// The device registered with Cloudflare, and its registration. It is stored as device.json.
//
// The API is the one the 1.1.1.1 application uses. It is undocumented and may change without notice. It is only
// needed once.
use std::net::{IpAddr, Ipv4Addr, SocketAddr};
use std::time::{Duration, SystemTime, UNIX_EPOCH};

use base64::{engine::general_purpose::STANDARD, Engine};
use rcgen::{KeyPair, PublicKeyData, PKCS_ECDSA_P256_SHA256};
use serde::{Deserialize, Serialize};
use serde_json::Value;
use tokio::net::{lookup_host, TcpStream};
use tokio::time::timeout;

use crate::http;
use crate::log::warning;

const HOST: &str = "api.cloudflareclient.com";
const PATH: &str = "/v0a4471/reg";
// With IP blocking, the address DNS gives may be cut off. The same API answers on these other Cloudflare ones.
// The certificate is always checked against the name, so only Cloudflare can answer.
const OTHER_ADDRESSES: [Ipv4Addr; 3] =
    [Ipv4Addr::new(162, 159, 192, 1), Ipv4Addr::new(162, 159, 197, 3), Ipv4Addr::new(162, 159, 36, 1)];
const CONNECT_TIMEOUT: Duration = Duration::from_secs(5);
const REQUEST_TIMEOUT: Duration = Duration::from_secs(10);
// The API requires the client version. The agent is generic: it neither names the application nor poses as another.
const HEADERS: [(&str, &str); 3] = [
    ("User-Agent", "warp-client/1.0"),
    ("CF-Client-Version", "a-6.35-4471"),
    ("Content-Type", "application/json"),
];

/// Holds a private key and a token: it is never written to any log.
#[derive(Clone, Serialize, Deserialize)]
pub struct Account {
    pub device_id: String,
    pub token: String,
    /// ECDSA P-256 private key (PKCS#8, base64) of the client certificate.
    pub private_key: String,
    /// Public key (SubjectPublicKeyInfo, base64) the tunnel server must present.
    pub server_public_key: String,
    #[serde(default)]
    pub endpoints: Vec<String>,
    #[serde(default)]
    pub addresses: Vec<String>,
    #[serde(default)]
    pub created: String,
}

impl Account {
    pub fn from_json(json: &str) -> Result<Account, String> {
        let account: Account = serde_json::from_str(json.trim_start_matches('\u{feff}'))
            .map_err(|error| format!("Not a WARP account: {}", error.classify_name()))?;
        if account.device_id.is_empty() || account.token.is_empty() {
            return Err("Not a WARP account.".into());
        }
        account.private_key_der()?;
        account.server_key_der()?;
        Ok(account)
    }

    pub fn to_json(&self) -> String {
        serde_json::to_string(self).unwrap_or_default()
    }

    pub fn private_key_der(&self) -> Result<Vec<u8>, String> {
        decode(&self.private_key, "private key")
    }

    pub fn server_key_der(&self) -> Result<Vec<u8>, String> {
        decode(&self.server_public_key, "server key")
    }
}

// serde_json quotes the input in its errors, and here that would include the key.
trait ClassifyName {
    fn classify_name(&self) -> &'static str;
}
impl ClassifyName for serde_json::Error {
    fn classify_name(&self) -> &'static str {
        match self.classify() {
            serde_json::error::Category::Data => "missing or wrong fields",
            _ => "invalid JSON",
        }
    }
}

fn decode(value: &str, what: &str) -> Result<Vec<u8>, String> {
    match STANDARD.decode(value) {
        Ok(bytes) if !bytes.is_empty() => Ok(bytes),
        _ => Err(format!("The account has no valid {what}.")),
    }
}

/// Creates an anonymous device. Doing so accepts Cloudflare's terms
/// (https://www.cloudflare.com/application/terms/): the caller must have shown them to the user.
pub async fn register() -> Result<Account, String> {
    // The first request asks for a WireGuard key. That protocol is never used: any 32 bytes will do.
    let key = KeyPair::generate_for(&PKCS_ECDSA_P256_SHA256).map_err(|error| error.to_string())?;
    let body = serde_json::json!({
        "key": STANDARD.encode(random::<32>()?),
        "install_id": "",
        "fcm_token": "",
        "tos": timestamp(SystemTime::now()),
        "model": "PC",
        "serial_number": random::<8>()?.iter().map(|byte| format!("{byte:02x}")).collect::<String>(),
        "os_version": "",
        "key_type": "curve25519",
        "tunnel_type": "wireguard",
        "locale": "en_US",
    });
    let device = send("POST", PATH, None, &body).await?;
    let (Some(id), Some(token)) = (device["id"].as_str(), device["token"].as_str()) else {
        return Err("Cloudflare did not return a device.".into());
    };
    if id.is_empty() || !id.bytes().all(|byte| byte.is_ascii_alphanumeric() || byte == b'-') || token.is_empty() {
        return Err("Cloudflare did not return a device.".into());
    }

    // The second one switches the device to MASQUE and enrolls the key that authenticates the tunnel.
    let body = serde_json::json!({
        "key": STANDARD.encode(key.subject_public_key_info()),
        "key_type": "secp256r1",
        "tunnel_type": "masque",
    });
    let enrolled = send("PATCH", &format!("{PATH}/{id}"), Some(token), &body).await?;
    create(id, token, &key.serialize_der(), &enrolled, SystemTime::now())
}

fn create(id: &str, token: &str, private_key: &[u8], enrolled: &Value, now: SystemTime) -> Result<Account, String> {
    let peer = &enrolled["config"]["peers"][0];
    let server_public_key: String = peer["public_key"]
        .as_str()
        .unwrap_or_default()
        .lines()
        .filter(|line| !line.starts_with("-----"))
        .map(str::trim)
        .collect();
    if decode(&server_public_key, "server key").is_err() {
        return Err("Cloudflare did not return the tunnel public key.".into());
    }
    let interface = &enrolled["config"]["interface"]["addresses"];
    Ok(Account {
        device_id: id.into(),
        token: token.into(),
        private_key: STANDARD.encode(private_key),
        server_public_key,
        endpoints: ["v4", "v6"]
            .iter()
            .filter_map(|family| parse_endpoint(peer["endpoint"][family].as_str()?))
            .map(|address| address.to_string())
            .collect(),
        addresses: ["v4", "v6"]
            .iter()
            .filter_map(|family| interface[family].as_str()?.parse::<IpAddr>().ok())
            .map(|address| address.to_string())
            .collect(),
        created: timestamp(now),
    })
}

// The API returns "162.159.198.2:0" or "[2606:4700:103::2]:0"; the port means nothing.
fn parse_endpoint(value: &str) -> Option<IpAddr> {
    let address = value.parse::<SocketAddr>().map(|endpoint| endpoint.ip()).or_else(|_| value.parse()).ok()?;
    (!address.is_unspecified()).then_some(address)
}

async fn send(method: &str, path: &str, bearer: Option<&str>, body: &Value) -> Result<Value, String> {
    let authorization = bearer.map(|token| format!("Bearer {token}"));
    let mut headers = HEADERS.to_vec();
    if let Some(value) = &authorization {
        headers.push(("Authorization", value));
    }
    let response = exchange(&addresses().await, method, path, &headers, body.to_string().as_bytes()).await?;
    let parsed: Value = serde_json::from_slice(&response.body).unwrap_or(Value::Null);
    if (200..300).contains(&response.status) {
        return Ok(parsed);
    }
    if response.status == 429 {
        return Err("Cloudflare is rate limiting registrations from this address. Try again later.".into());
    }
    // Cloudflare's reason is the only useful thing if the API changes one day. It carries no credentials.
    let error = &parsed["errors"][0];
    Err(format!(
        "Cloudflare rejected the request ({}: {} {}).",
        response.status,
        error["code"],
        error["message"].as_str().unwrap_or("")
    ))
}

fn random<const N: usize>() -> Result<[u8; N], String> {
    let mut bytes = [0u8; N];
    rustls::crypto::ring::default_provider()
        .secure_random
        .fill(&mut bytes)
        .map_err(|_| "No random numbers available.".to_string())?;
    Ok(bytes)
}

/// `yyyy-MM-ddTHH:mm:ss.fffZ` in UTC.
fn timestamp(time: SystemTime) -> String {
    let elapsed = time.duration_since(UNIX_EPOCH).unwrap_or_default();
    let seconds = elapsed.as_secs();
    let (day, time) = ((seconds / 86400) as i64, seconds % 86400);
    // Days since 1970 to civil date (Howard Hinnant's algorithm).
    let shifted = day + 719_468;
    let era = shifted / 146_097;
    let of_era = shifted - era * 146_097;
    let year_of_era = (of_era - of_era / 1460 + of_era / 36524 - of_era / 146_096) / 365;
    let of_year = of_era - (365 * year_of_era + year_of_era / 4 - year_of_era / 100);
    let shifted_month = (5 * of_year + 2) / 153;
    let date = of_year - (153 * shifted_month + 2) / 5 + 1;
    let month = if shifted_month < 10 { shifted_month + 3 } else { shifted_month - 9 };
    let year = year_of_era + era * 400 + i64::from(month <= 2);
    format!(
        "{year:04}-{month:02}-{date:02}T{:02}:{:02}:{:02}.{:03}Z",
        time / 3600,
        time / 60 % 60,
        time % 60,
        elapsed.subsec_millis()
    )
}

// The ones from DNS first, then the others.
async fn addresses() -> Vec<SocketAddr> {
    let found = timeout(CONNECT_TIMEOUT, lookup_host((HOST, 443))).await.ok().and_then(Result::ok);
    let mut list: Vec<SocketAddr> = found.map(Iterator::collect).unwrap_or_default();
    list.sort_by_key(|address| !address.is_ipv4());
    list.truncate(2);
    list.extend(OTHER_ADDRESSES.map(|address| SocketAddr::from((address, 443))));
    list
}

// Tries the addresses in order until one answers. An error response from the API counts as an answer.
async fn exchange(
    addresses: &[SocketAddr],
    method: &str,
    path: &str,
    headers: &[(&str, &str)],
    body: &[u8],
) -> Result<http::Response, String> {
    let mut failure = String::new();
    for &address in addresses {
        let attempt = async {
            let stream = timeout(CONNECT_TIMEOUT, TcpStream::connect(address))
                .await
                .map_err(|_| "no answer".to_string())?
                .map_err(|error| error.to_string())?;
            timeout(REQUEST_TIMEOUT, http::request(stream, HOST, method, path, headers, body))
                .await
                .map_err(|_| "no answer".to_string())?
        };
        match attempt.await {
            Ok(response) => return Ok(response),
            Err(error) => {
                warning!("Cannot reach {HOST} at {}: {error}", address.ip());
                failure = error;
            }
        }
    }
    Err(format!("Cannot reach {HOST}: {failure}"))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn timestamps_are_civil_utc() {
        assert_eq!(timestamp(UNIX_EPOCH), "1970-01-01T00:00:00.000Z");
        assert_eq!(timestamp(UNIX_EPOCH + Duration::from_millis(1_709_251_199_250)), "2024-02-29T23:59:59.250Z");
    }

    #[test]
    fn builds_the_account_from_the_enrollment() {
        let enrolled = serde_json::json!({"config": {
            "peers": [{"public_key": "-----BEGIN PUBLIC KEY-----\nAAEC\nAwQF\n-----END PUBLIC KEY-----\n",
                       "endpoint": {"v4": "162.159.198.2:0", "v6": "[2606:4700:103::2]:0"}}],
            "interface": {"addresses": {"v4": "172.16.0.2", "v6": "2606:4700:110::1"}}}});
        let account = create("id-1", "secret", &[1, 2, 3], &enrolled, UNIX_EPOCH).unwrap();
        assert_eq!(account.server_public_key, "AAECAwQF");
        assert_eq!(account.endpoints, ["162.159.198.2", "2606:4700:103::2"]);
        assert_eq!(account.addresses, ["172.16.0.2", "2606:4700:110::1"]);
        let again = Account::from_json(&format!("\u{feff}{}", account.to_json())).unwrap();
        assert_eq!(again.private_key, account.private_key);
    }

    // Needs the network: cargo test -- --ignored. Registers nothing, it asks for a device that does not exist.
    #[test]
    #[ignore]
    fn another_address_answers_when_the_first_is_blocked() {
        let runtime = tokio::runtime::Builder::new_current_thread().enable_all().build().unwrap();
        let path = format!("{PATH}/00000000-0000-0000-0000-000000000000");
        for alternative in OTHER_ADDRESSES {
            let list = [SocketAddr::from(([192, 0, 2, 1], 443)), SocketAddr::from((alternative, 443))];
            let response = runtime.block_on(exchange(&list, "GET", &path, &HEADERS, &[])).unwrap();
            assert_eq!(response.status, 404, "{alternative}");
            assert!(String::from_utf8_lossy(&response.body).contains("Registration not found"), "{alternative}");
        }
    }

    #[test]
    fn errors_never_quote_the_input() {
        let error = Account::from_json(r#"{"device_id": 5, "token": "SECRET"}"#).err().unwrap();
        assert!(!error.contains("SECRET"), "{error}");
        assert!(Account::from_json("{}").is_err());
    }
}
