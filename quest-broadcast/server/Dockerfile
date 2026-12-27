FROM --platform=$BUILDPLATFORM golang:1.25-alpine AS build
ARG TARGETOS
ARG TARGETARCH
WORKDIR /src
COPY go.mod main.go ./
RUN CGO_ENABLED=0 GOOS=$TARGETOS GOARCH=$TARGETARCH go build -trimpath -ldflags="-s -w" -o /login-server .

# Nothing but the binary and the root certificates.
FROM scratch
COPY --from=build /etc/ssl/certs/ca-certificates.crt /etc/ssl/certs/
COPY --from=build /login-server /login-server
USER 65532:65532
EXPOSE 8080
HEALTHCHECK --interval=60s --timeout=5s CMD ["/login-server", "-health"]
ENTRYPOINT ["/login-server"]
