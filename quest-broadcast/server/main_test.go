package main

import (
	"bytes"
	"io"
	"log"
	"net/http"
	"net/http/httptest"
	"net/url"
	"os"
	"strings"
	"testing"
	"time"
)

type seen struct {
	path string
	form url.Values
}

func setup(t *testing.T, status int, answer string) (*httptest.Server, *[]seen) {
	var requests []seen
	google := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		_ = r.ParseForm()
		requests = append(requests, seen{r.URL.Path, r.PostForm})
		w.WriteHeader(status)
		_, _ = io.WriteString(w, answer)
	}))
	t.Cleanup(google.Close)
	b := &broker{id: "the-id", secret: "the-secret", google: google.URL, ipHeader: "CF-Connecting-IP", client: google.Client()}
	server := httptest.NewServer(b.routes())
	t.Cleanup(server.Close)
	return server, &requests
}

func post(t *testing.T, address, body string, ip ...string) (int, string) {
	request, err := http.NewRequest(http.MethodPost, address, strings.NewReader(body))
	if err != nil {
		t.Fatal(err)
	}
	request.Header.Set("Content-Type", "application/x-www-form-urlencoded")
	if len(ip) > 0 {
		request.Header.Set("CF-Connecting-IP", ip[0])
	}
	response, err := http.DefaultClient.Do(request)
	if err != nil {
		t.Fatal(err)
	}
	defer response.Body.Close()
	answer, _ := io.ReadAll(response.Body)
	if response.Header.Get("Cache-Control") != "no-store" && response.StatusCode < 404 {
		t.Error("answer can be cached")
	}
	return response.StatusCode, string(answer)
}

func TestDeviceCodeAddsOnlyTheIdentifier(t *testing.T) {
	server, requests := setup(t, 200, `{"user_code":"ABC"}`)
	status, body := post(t, server.URL+"/device/code", "client_id=forged&client_secret=forged")
	if status != 200 || body != `{"user_code":"ABC"}` || len(*requests) != 1 {
		t.Fatal(status, body, len(*requests))
	}
	got := (*requests)[0]
	if got.path != "/device/code" || got.form.Get("client_id") != "the-id" || got.form.Get("scope") != youtubeScope || got.form.Has("client_secret") {
		t.Fatal(got)
	}
}

func TestOnlyTheYouTubeScope(t *testing.T) {
	server, requests := setup(t, 200, `{}`)
	if status, _ := post(t, server.URL+"/device/code", "scope="+url.QueryEscape("https://mail.google.com/")); status != 400 || len(*requests) != 0 {
		t.Fatal(status, len(*requests))
	}
}

func TestTokenGrants(t *testing.T) {
	server, requests := setup(t, 428, `{"error":"authorization_pending"}`)
	status, body := post(t, server.URL+"/token", url.Values{"grant_type": {deviceGrant}, "device_code": {"d&1"}, "extra": {"x"}}.Encode())
	if status != 428 || !strings.Contains(body, "authorization_pending") {
		t.Fatal("Google's status and error must pass through", status, body)
	}
	got := (*requests)[0].form
	if got.Get("client_secret") != "the-secret" || got.Get("device_code") != "d&1" || got.Get("grant_type") != deviceGrant || got.Has("extra") {
		t.Fatal(got)
	}
	post(t, server.URL+"/token", "grant_type=refresh_token&refresh_token=r&device_code=no")
	got = (*requests)[1].form
	if got.Get("refresh_token") != "r" || got.Has("device_code") {
		t.Fatal(got)
	}
	for _, bad := range []string{"grant_type=authorization_code&code=1", "grant_type=client_credentials", "grant_type=refresh_token", "%zz"} {
		if status, _ := post(t, server.URL+"/token", bad); status != 400 {
			t.Error(bad, status)
		}
	}
	if len(*requests) != 2 {
		t.Fatal("a rejected request reached Google", len(*requests))
	}
}

func TestLimits(t *testing.T) {
	server, requests := setup(t, 200, `{}`)
	for i := 0; i < codesPerAddress; i++ {
		if status, _ := post(t, server.URL+"/device/code", "", "1.2.3.4"); status != 200 {
			t.Fatal(i, status)
		}
	}
	if status, body := post(t, server.URL+"/device/code", "", "1.2.3.4"); status != 429 || !strings.Contains(body, "rate_limit_exceeded") {
		t.Fatal(status, body)
	}
	if status, _ := post(t, server.URL+"/device/code", "", "5.6.7.8"); status != 200 {
		t.Fatal("another address was blocked", status)
	}
	if status, _ := post(t, server.URL+"/token", strings.Repeat("a", maxRequest+1)); status != 400 || len(*requests) != codesPerAddress+1 {
		t.Fatal(status, len(*requests))
	}

	var l limiter
	now := time.Unix(600, 0)
	for i := 0; i < maxAddresses; i++ {
		l.allow("x"+strings.Repeat("y", i%7)+string(rune(i)), 5, now)
	}
	if len(l.seen) > maxAddresses || l.total > overall {
		t.Fatal(len(l.seen), l.total)
	}
	if !l.allow("new", 5, now.Add(time.Minute)) {
		t.Fatal("the next minute must start empty")
	}
}

func TestGoogleDown(t *testing.T) {
	b := &broker{id: "i", secret: "s", google: "http://127.0.0.1:1", client: &http.Client{Timeout: time.Second}}
	server := httptest.NewServer(b.routes())
	defer server.Close()
	if status, body := post(t, server.URL+"/device/code", ""); status != 502 || !strings.Contains(body, "temporarily_unavailable") {
		t.Fatal(status, body)
	}
}

func TestNothingSensitiveIsLogged(t *testing.T) {
	var output bytes.Buffer
	log.SetOutput(&output)
	defer log.SetOutput(os.Stderr)
	server, _ := setup(t, 401, `{"error":"invalid_client","access_token":"secret-token"}`)
	post(t, server.URL+"/token", "grant_type=refresh_token&refresh_token=private-refresh")
	for _, word := range []string{"private-refresh", "secret-token", "the-secret"} {
		if strings.Contains(output.String(), word) {
			t.Fatal("logged " + word)
		}
	}
}
