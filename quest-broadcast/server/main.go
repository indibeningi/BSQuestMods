// Sign-in server for Quest Broadcast.
//
// A headset cannot carry the Google client secret, so it sends its device-code sign-in here.
// The server adds the client id and secret, forwards the request to Google and returns
// Google's answer unchanged. It stores nothing and never logs a request or a response.
package main

import (
	"context"
	"errors"
	"flag"
	"io"
	"log"
	"net"
	"net/http"
	"net/url"
	"os"
	"os/signal"
	"runtime/debug"
	"strings"
	"sync"
	"syscall"
	"time"
)

const (
	youtubeScope = "https://www.googleapis.com/auth/youtube"
	deviceGrant  = "urn:ietf:params:oauth:grant-type:device_code"

	maxRequest  = 4 << 10
	maxResponse = 64 << 10

	// Requests per minute. A headset waiting for its owner to type the code asks 12 times a minute.
	perAddress      = 90
	codesPerAddress = 10
	overall         = 900
	maxAddresses    = 4096
)

// limiter counts requests in one-minute windows. Its memory is bounded.
type limiter struct {
	mu     sync.Mutex
	minute int64
	total  int
	seen   map[string]int
}

func (l *limiter) allow(key string, max int, now time.Time) bool {
	l.mu.Lock()
	defer l.mu.Unlock()
	if minute := now.Unix() / 60; minute != l.minute || l.seen == nil {
		l.minute, l.total, l.seen = minute, 0, map[string]int{}
	}
	count, known := l.seen[key]
	if count >= max || l.total >= overall || (!known && len(l.seen) >= maxAddresses) {
		return false
	}
	l.seen[key] = count + 1
	l.total++
	return true
}

type broker struct {
	id, secret string
	google     string // Base address of Google's OAuth endpoints.
	ipHeader   string // Header set by the reverse proxy with the visitor's address.
	client     *http.Client
	limit      limiter
}

func reply(w http.ResponseWriter, status int, body []byte) {
	w.Header().Set("Content-Type", "application/json")
	w.Header().Set("Cache-Control", "no-store")
	w.Header().Set("X-Content-Type-Options", "nosniff")
	w.WriteHeader(status)
	_, _ = w.Write(body)
}

func fail(w http.ResponseWriter, status int, code string) {
	reply(w, status, []byte(`{"error":"`+code+`"}`))
}

func (b *broker) address(r *http.Request) string {
	if value := strings.TrimSpace(r.Header.Get(b.ipHeader)); value != "" && len(value) <= 64 {
		return value
	}
	host, _, err := net.SplitHostPort(r.RemoteAddr)
	if err != nil {
		return r.RemoteAddr
	}
	return host
}

// read applies the limits and parses the form body.
func (b *broker) read(w http.ResponseWriter, r *http.Request, kind string, max int) (url.Values, bool) {
	if !b.limit.allow(kind+" "+b.address(r), max, time.Now()) {
		w.Header().Set("Retry-After", "60")
		fail(w, http.StatusTooManyRequests, "rate_limit_exceeded")
		return nil, false
	}
	body, err := io.ReadAll(http.MaxBytesReader(w, r.Body, maxRequest))
	if err != nil {
		fail(w, http.StatusBadRequest, "invalid_request")
		return nil, false
	}
	form, err := url.ParseQuery(string(body))
	if err != nil {
		fail(w, http.StatusBadRequest, "invalid_request")
		return nil, false
	}
	return form, true
}

func (b *broker) forward(w http.ResponseWriter, r *http.Request, path string, form url.Values) {
	request, err := http.NewRequestWithContext(r.Context(), http.MethodPost, b.google+path, strings.NewReader(form.Encode()))
	if err != nil {
		fail(w, http.StatusBadGateway, "temporarily_unavailable")
		return
	}
	request.Header.Set("Content-Type", "application/x-www-form-urlencoded")
	response, err := b.client.Do(request)
	if err != nil {
		log.Print("Google did not answer")
		fail(w, http.StatusBadGateway, "temporarily_unavailable")
		return
	}
	defer response.Body.Close()
	body, err := io.ReadAll(io.LimitReader(response.Body, maxResponse))
	if err != nil {
		fail(w, http.StatusBadGateway, "temporarily_unavailable")
		return
	}
	if response.StatusCode == http.StatusUnauthorized {
		log.Print("Google rejected the client credentials: check GOOGLE_CLIENT_ID and GOOGLE_CLIENT_SECRET")
	}
	reply(w, response.StatusCode, body)
}

func (b *broker) deviceCode(w http.ResponseWriter, r *http.Request) {
	form, ok := b.read(w, r, "code", codesPerAddress)
	if !ok {
		return
	}
	if scope := form.Get("scope"); scope != "" && scope != youtubeScope {
		fail(w, http.StatusBadRequest, "invalid_scope")
		return
	}
	b.forward(w, r, "/device/code", url.Values{"client_id": {b.id}, "scope": {youtubeScope}})
}

func (b *broker) token(w http.ResponseWriter, r *http.Request) {
	form, ok := b.read(w, r, "token", perAddress)
	if !ok {
		return
	}
	grant := form.Get("grant_type")
	field := map[string]string{deviceGrant: "device_code", "refresh_token": "refresh_token"}[grant]
	if field == "" {
		fail(w, http.StatusBadRequest, "unsupported_grant_type")
		return
	}
	value := form.Get(field)
	if value == "" {
		fail(w, http.StatusBadRequest, "invalid_request")
		return
	}
	b.forward(w, r, "/token", url.Values{"client_id": {b.id}, "client_secret": {b.secret}, "grant_type": {grant}, field: {value}})
}

func (b *broker) routes() http.Handler {
	mux := http.NewServeMux()
	mux.HandleFunc("POST /device/code", b.deviceCode)
	mux.HandleFunc("POST /token", b.token)
	mux.HandleFunc("GET /healthz", func(w http.ResponseWriter, _ *http.Request) { _, _ = io.WriteString(w, "ok\n") })
	mux.HandleFunc("GET /{$}", func(w http.ResponseWriter, _ *http.Request) {
		_, _ = io.WriteString(w, "Quest Broadcast sign-in server. https://indibeningi.github.io/BSQuestMods/\n")
	})
	return mux
}

func environment(name, fallback string) string {
	if value := strings.TrimSpace(os.Getenv(name)); value != "" {
		return value
	}
	return fallback
}

// healthy is what the container health check runs: the image has no shell and no curl.
func healthy(port string) bool {
	client := &http.Client{Timeout: 3 * time.Second}
	response, err := client.Get("http://127.0.0.1:" + port + "/healthz")
	if err != nil {
		return false
	}
	defer response.Body.Close()
	return response.StatusCode == http.StatusOK
}

func main() {
	check := flag.Bool("health", false, "check that the server on this machine answers, then exit")
	flag.Parse()
	port := environment("PORT", "8080")
	if *check {
		if !healthy(port) {
			os.Exit(1)
		}
		return
	}

	b := &broker{
		id:       environment("GOOGLE_CLIENT_ID", ""),
		secret:   environment("GOOGLE_CLIENT_SECRET", ""),
		google:   "https://oauth2.googleapis.com",
		ipHeader: environment("CLIENT_IP_HEADER", "CF-Connecting-IP"),
		client: &http.Client{
			Timeout:       15 * time.Second,
			Transport:     &http.Transport{Proxy: http.ProxyFromEnvironment, ForceAttemptHTTP2: true, MaxIdleConns: 4, IdleConnTimeout: 90 * time.Second, TLSHandshakeTimeout: 8 * time.Second},
			CheckRedirect: func(*http.Request, []*http.Request) error { return http.ErrUseLastResponse },
		},
	}
	if b.id == "" || b.secret == "" {
		log.Fatal("Set GOOGLE_CLIENT_ID and GOOGLE_CLIENT_SECRET")
	}

	// Keep the heap small: there is nothing here worth caching.
	debug.SetGCPercent(50)
	debug.SetMemoryLimit(16 << 20)

	server := &http.Server{
		Addr:              ":" + port,
		Handler:           b.routes(),
		ReadHeaderTimeout: 5 * time.Second,
		ReadTimeout:       10 * time.Second,
		WriteTimeout:      25 * time.Second,
		IdleTimeout:       30 * time.Second,
		MaxHeaderBytes:    16 << 10, // Cloudflare adds several headers of its own.
		ErrorLog:          log.New(io.Discard, "", 0),
	}
	stop, cancel := signal.NotifyContext(context.Background(), os.Interrupt, syscall.SIGTERM)
	defer cancel()
	go func() {
		<-stop.Done()
		grace, done := context.WithTimeout(context.Background(), 5*time.Second)
		defer done()
		_ = server.Shutdown(grace)
	}()
	log.Printf("Listening on port %s", port)
	if err := server.ListenAndServe(); err != nil && !errors.Is(err, http.ErrServerClosed) {
		log.Fatal(err)
	}
}
