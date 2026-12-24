package dazzleupdater_test

import (
	"crypto/ed25519"
	"encoding/base64"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"runtime"
	"sync"
	"testing"

	dazzleupdater "github.com/fastforgedev/dazzle/bindings/go"
)

// These tests share native singletons; do not run them with t.Parallel.
func TestConfigurationAndActionErrors(t *testing.T) {
	u := dazzleupdater.UpdaterInstance()
	s := dazzleupdater.ReleaseIndexSourceInstance()
	if u != dazzleupdater.UpdaterInstance() || s != dazzleupdater.ReleaseIndexSourceInstance() {
		t.Fatal("instance accessors must return the same wrappers")
	}
	t.Cleanup(func() {
		u.SetSource("")
		u.SetCurrentVersion("")
		u.SetPublicKey("")
		s.SetURL("")
	})
	u.SetSource("")
	if got := u.Source(); got != "release-index" {
		t.Fatalf("default source = %q", got)
	}
	for _, value := range []string{"https://example.com/releases.json", "https://例子.example/更新.json", ""} {
		s.SetURL(value)
		if got := s.URL(); got != value {
			t.Fatalf("URL = %q, want %q", got, value)
		}
	}
	s.SetURL("https://example.com/index.json\x00ignored")
	if got := s.URL(); got != "https://example.com/index.json" {
		t.Fatalf("NUL-terminated URL = %q", got)
	}
	s.SetURL("")
	u.SetCurrentVersion("1.4.0")
	if got := u.CurrentVersion(); got != "1.4.0" {
		t.Fatalf("current version = %q", got)
	}
	for _, value := range []string{"11qYAYKxCrfVS/7TyWQHOg7hcvPapiMlrwIaaPcHURo=", ""} {
		u.SetPublicKey(value)
		if got := u.PublicKey(); got != value {
			t.Fatalf("public key = %q, want %q", got, value)
		}
	}
	if u.IsUpdateAvailable() || u.IsUpdateDownloaded() || u.UpdateVersion() != "" || u.UpdateSize() != 0 {
		t.Fatal("unexpected initial update state")
	}
	u.CancelDownload()
	if got := u.DownloadProgress(); got != 0 {
		t.Fatalf("initial progress = %v", got)
	}
	if u.DownloadUpdate() || u.ErrorCode() != "no-update" {
		t.Fatalf("download without a check: %s: %s", u.ErrorCode(), u.ErrorMessage())
	}
	if u.InstallUpdate() || u.ErrorCode() != "no-update" {
		t.Fatalf("install without a download: %s: %s", u.ErrorCode(), u.ErrorMessage())
	}
	u.SetSource("missing-source")
	if u.Source() != "missing-source" || u.CheckForUpdates() {
		t.Fatal("unknown source should be accepted as configuration but fail its check")
	}
	// Linux builds without libcurl intentionally have no HTTP implementation.
	if u.ErrorCode() == "unsupported-platform" {
		t.Skip("native core has no update-check implementation")
	}
	if u.ErrorCode() != "unknown-source" || u.ErrorMessage() == "" {
		t.Fatalf("unknown source: %s: %s", u.ErrorCode(), u.ErrorMessage())
	}
	u.SetSource("")
	if u.CheckForUpdates() || u.ErrorCode() != "invalid-index" {
		t.Fatalf("missing URL: %s: %s", u.ErrorCode(), u.ErrorMessage())
	}
}

func TestSignedDownload(t *testing.T) {
	platform := map[string]string{"darwin": "macos", "linux": "linux", "windows": "windows"}[runtime.GOOS]
	if platform == "" {
		t.Skip("no desktop HTTP implementation on this platform")
	}
	payload := []byte("a signed Go binding test payload; never installed")
	publicKey, privateKey, err := ed25519.GenerateKey(nil)
	if err != nil {
		t.Fatal(err)
	}
	signature := base64.StdEncoding.EncodeToString(ed25519.Sign(privateKey, payload))
	format := "zip"
	if platform == "windows" {
		format = "exe"
	}
	// Every process gets a distinct cache filename, including concurrent test runs.
	assetPath := "/go-binding-" + base64.RawURLEncoding.EncodeToString(publicKey) + "." + format
	mux := http.NewServeMux()
	server := httptest.NewServer(mux)
	defer server.Close()
	mux.HandleFunc(assetPath, func(w http.ResponseWriter, r *http.Request) {
		_, _ = w.Write(payload)
	})
	const largeAnnouncedSize int64 = 1<<33 + 123 // Exercise a non-zero value beyond 32 bits.
	writeIndex := func(w http.ResponseWriter, size int64) {
		w.Header().Set("Content-Type", "application/json")
		_ = json.NewEncoder(w).Encode(map[string]any{
			"schema": 1,
			"releases": []any{map[string]any{
				"version": "2.0.0", "displayVersion": "第二版", "releaseNotes": "## 更新\n\nGo 支持",
				"releaseNotesUrl": server.URL + "/notes",
				"assets": []any{map[string]any{
					"platform": platform, "arch": "universal", "format": format,
					"url": server.URL + assetPath, "size": size, "signature": signature,
				}},
			}},
		})
	}
	mux.HandleFunc("/releases-large.json", func(w http.ResponseWriter, r *http.Request) {
		writeIndex(w, largeAnnouncedSize)
	})
	mux.HandleFunc("/releases.json", func(w http.ResponseWriter, r *http.Request) {
		writeIndex(w, int64(len(payload)))
	})
	u := dazzleupdater.UpdaterInstance()
	s := dazzleupdater.ReleaseIndexSourceInstance()
	u.SetSource("")
	u.SetCurrentVersion("1.0.0")
	u.SetPublicKey(base64.StdEncoding.EncodeToString(publicKey))
	s.SetURL(server.URL + "/releases.json")
	t.Cleanup(func() {
		// Starting a new check clears the last result and download state.
		s.SetURL("")
		s.SetAcceptLanguage("")
		u.SetChannel("")
		u.SetDistribution("")
		u.SetStoreAppID("")
		u.SetStoreURL("")
		u.CheckForUpdates()
		u.SetPublicKey("")
		u.SetCurrentVersion("")
	})
	// Verify 64-bit size metadata crosses the C ABI before exercising the real-size download.
	s.SetURL(server.URL + "/releases-large.json")
	if !u.CheckForUpdates() {
		if u.ErrorCode() == "unsupported-platform" {
			t.Skip("native core has no update-check implementation")
		}
		t.Fatalf("check (large size): %s: %s", u.ErrorCode(), u.ErrorMessage())
	}
	if u.UpdateSize() != largeAnnouncedSize {
		t.Fatalf("expected 64-bit UpdateSize %d, got %d", largeAnnouncedSize, u.UpdateSize())
	}
	s.SetURL(server.URL + "/releases.json")
	if !u.CheckForUpdates() {
		t.Fatalf("check: %s: %s", u.ErrorCode(), u.ErrorMessage())
	}
	if !u.IsUpdateAvailable() || u.UpdateVersion() != "2.0.0" || u.UpdateDisplayVersion() != "第二版" ||
		u.UpdateReleaseNotes() != "## 更新\n\nGo 支持" || u.UpdateReleaseNotesURL() != server.URL+"/notes" ||
		u.UpdateSize() != int64(len(payload)) || u.ErrorCode() != "" || u.ErrorMessage() != "" {
		t.Fatal("release metadata did not cross the C ABI correctly")
	}
	if !u.DownloadUpdate() {
		t.Fatalf("download: %s: %s", u.ErrorCode(), u.ErrorMessage())
	}
	if !u.IsUpdateDownloaded() || u.DownloadProgress() != 1 {
		t.Fatal("signed download did not finish")
	}
	// A new check clears the download; a different key must reject the same payload.
	if !u.CheckForUpdates() || u.IsUpdateDownloaded() {
		t.Fatal("check did not clear the downloaded state")
	}
	u.SetPublicKey(base64.StdEncoding.EncodeToString(make([]byte, ed25519.PublicKeySize)))
	if u.DownloadUpdate() || u.ErrorCode() != "signature" || u.IsUpdateDownloaded() {
		t.Fatalf("wrong key: %s: %s", u.ErrorCode(), u.ErrorMessage())
	}
	u.SetCurrentVersion("2.0.0")
	if !u.CheckForUpdates() || u.IsUpdateAvailable() || u.UpdateVersion() != "" || u.UpdateSize() != 0 {
		t.Fatal("up-to-date check did not clear release metadata")
	}
}

func TestAcceptLanguageChannelDistributionAndStore(t *testing.T) {
	platform := map[string]string{"darwin": "macos", "linux": "linux", "windows": "windows"}[runtime.GOOS]
	if platform == "" {
		t.Skip("no desktop HTTP implementation on this platform")
	}
	payload := []byte("signed payload for accept-language isolation test")
	publicKey, privateKey, err := ed25519.GenerateKey(nil)
	if err != nil {
		t.Fatal(err)
	}
	signature := base64.StdEncoding.EncodeToString(ed25519.Sign(privateKey, payload))
	format := "zip"
	if platform == "windows" {
		format = "exe"
	}
	assetPath := "/go-lang-" + base64.RawURLEncoding.EncodeToString(publicKey) + "." + format

	var lastIndexAccept []string
	var lastAssetAccept []string
	var lastQueryChannel, lastQueryDistribution string

	mux := http.NewServeMux()
	server := httptest.NewServer(mux)
	defer server.Close()
	mux.HandleFunc(assetPath, func(w http.ResponseWriter, r *http.Request) {
		lastAssetAccept = append([]string(nil), r.Header.Values("Accept-Language")...)
		_, _ = w.Write(payload)
	})
	mux.HandleFunc("/releases/index.json", func(w http.ResponseWriter, r *http.Request) {
		lastIndexAccept = append([]string(nil), r.Header.Values("Accept-Language")...)
		lastQueryChannel = r.URL.Query().Get("channel")
		lastQueryDistribution = r.URL.Query().Get("distribution")
		lang := r.Header.Get("Accept-Language")
		notes := "Default notes"
		notesURL := server.URL + "/notes/default"
		if lang == "zh-Hans" {
			notes = "简体中文更新说明"
			notesURL = server.URL + "/notes/zh-Hans"
		} else if lang == "en-US" {
			notes = "English release notes"
			notesURL = server.URL + "/notes/en-US"
		}
		w.Header().Set("Content-Type", "application/json")
		var release map[string]any
		if lastQueryDistribution == "standalone" {
			release = map[string]any{
				"version": "2.0.0", "channel": lastQueryChannel, "distribution": "standalone",
				"releaseNotes": notes, "releaseNotesUrl": notesURL,
				"assets": []any{map[string]any{
					"platform": platform, "arch": "universal", "format": format,
					"url": server.URL + assetPath, "size": len(payload), "signature": signature,
				}},
			}
		} else {
			release = map[string]any{
				"version": "1.1.0", "channel": lastQueryChannel, "distribution": lastQueryDistribution,
				"storeAppId": "AbCdEf12", "releaseNotes": notes, "releaseNotesUrl": notesURL,
				"assets": []any{},
			}
		}
		_ = json.NewEncoder(w).Encode(map[string]any{"schema": 1, "releases": []any{release}})
	})

	u := dazzleupdater.UpdaterInstance()
	s := dazzleupdater.ReleaseIndexSourceInstance()
	t.Cleanup(func() {
		s.SetURL("")
		s.SetAcceptLanguage("")
		u.SetChannel("")
		u.SetDistribution("")
		u.SetStoreAppID("")
		u.SetStoreURL("")
		u.SetPublicKey("")
		u.SetCurrentVersion("")
		u.CheckForUpdates()
	})

	u.SetSource("")
	u.SetCurrentVersion("1.0.0")
	u.SetPublicKey(base64.StdEncoding.EncodeToString(publicKey))
	s.SetURL(server.URL + "/releases/index.json")

	// Runtime switch zh-Hans -> en-US on the same URL, plus download header isolation.
	s.SetAcceptLanguage("zh-Hans")
	if !u.CheckForUpdates() {
		if u.ErrorCode() == "unsupported-platform" {
			t.Skip("native core has no HTTP implementation")
		}
		t.Fatalf("zh-Hans check: %s: %s", u.ErrorCode(), u.ErrorMessage())
	}
	if len(lastIndexAccept) != 1 || lastIndexAccept[0] != "zh-Hans" {
		t.Fatalf("unexpected Accept-Language headers: %v", lastIndexAccept)
	}
	if u.UpdateReleaseNotes() != "简体中文更新说明" || u.UpdateReleaseNotesURL() != server.URL+"/notes/zh-Hans" {
		t.Fatalf("unexpected zh-Hans notes: %q %q", u.UpdateReleaseNotes(), u.UpdateReleaseNotesURL())
	}
	if !u.DownloadUpdate() {
		t.Fatalf("download: %s: %s", u.ErrorCode(), u.ErrorMessage())
	}
	for _, h := range lastAssetAccept {
		if h == "zh-Hans" {
			t.Fatalf("installer download inherited Accept-Language: %v", lastAssetAccept)
		}
	}

	// Switch to en-US immediately on the same URL without caching zh-Hans content.
	s.SetAcceptLanguage("en-US")
	if !u.CheckForUpdates() {
		t.Fatalf("en-US check: %s: %s", u.ErrorCode(), u.ErrorMessage())
	}
	if u.UpdateReleaseNotes() != "English release notes" || u.UpdateReleaseNotesURL() != server.URL+"/notes/en-US" {
		t.Fatalf("unexpected en-US notes: %q %q", u.UpdateReleaseNotes(), u.UpdateReleaseNotesURL())
	}

	// beta + testflight with assets: [] -> open-store action and no self-update.
	u.SetChannel("beta")
	u.SetDistribution("testflight")
	if !u.CheckForUpdates() {
		t.Fatalf("testflight check: %s: %s", u.ErrorCode(), u.ErrorMessage())
	}
	if lastQueryChannel != "beta" || lastQueryDistribution != "testflight" {
		t.Fatalf("unexpected query params: channel=%q distribution=%q", lastQueryChannel, lastQueryDistribution)
	}
	if !u.IsUpdateAvailable() || u.UpdateAction() != "open-store" ||
		u.UpdateChannel() != "beta" || u.UpdateDistribution() != "testflight" ||
		u.UpdateStoreURL() != "https://testflight.apple.com/join/AbCdEf12" {
		t.Fatalf("unexpected store update metadata: action=%q channel=%q dist=%q url=%q",
			u.UpdateAction(), u.UpdateChannel(), u.UpdateDistribution(), u.UpdateStoreURL())
	}
	if u.DownloadUpdate() || u.ErrorCode() != "no-update" {
		t.Fatalf("store update must not download: %s", u.ErrorCode())
	}
}

func TestUpdaterUIConfiguration(t *testing.T) {
	ui := dazzleupdater.UpdaterUIInstance()
	if ui != dazzleupdater.UpdaterUIInstance() {
		t.Fatal("UI instance accessor returned a different wrapper")
	}
	// These settings are in-memory; do not change the user's persisted preferences
	// or open native windows from a Go test process without a UI event loop.
	name, accent, appearance, background, allowed := ui.AppName(), ui.AccentColor(), ui.Appearance(), ui.BackgroundColor(), ui.IsAutomaticDownloadsAllowed()
	t.Cleanup(func() {
		ui.SetAppName(name)
		ui.SetAccentColor(accent)
		ui.SetAppearance(appearance)
		ui.SetBackgroundColor(background)
		ui.SetAutomaticDownloadsAllowed(allowed)
	})
	ui.SetAppName("示例 Go App")
	if ui.AppName() != "示例 Go App" || ui.IsVisible() {
		t.Fatal("UI name or visibility did not round-trip")
	}
	ui.SetAccentColor("#7C3AED")
	ui.SetAccentColor("invalid")
	if ui.AccentColor() != "#7C3AED" {
		t.Fatal("invalid accent replaced the configured colour")
	}
	ui.SetAppearance("dark")
	ui.SetAppearance("invalid")
	if ui.Appearance() != "dark" {
		t.Fatal("invalid appearance replaced the configured value")
	}
	ui.SetAppearance("")
	if ui.Appearance() != "system" {
		t.Fatal("empty appearance did not restore system")
	}
	ui.SetBackgroundColor("#1E1E2E")
	ui.SetBackgroundColor("invalid")
	if ui.BackgroundColor() != "#1E1E2E" {
		t.Fatal("invalid background replaced the configured colour")
	}
	ui.SetBackgroundColor("")
	if ui.BackgroundColor() != "" {
		t.Fatal("empty background did not restore default")
	}
	ui.SetAutomaticDownloadsAllowed(false)
	if ui.IsAutomaticDownloadsAllowed() || ui.IsAutomaticDownloadsEnabled() {
		t.Fatal("automatic downloads should be disallowed")
	}
	ui.SetAutomaticDownloadsAllowed(true)
	if !ui.IsAutomaticDownloadsAllowed() {
		t.Fatal("automatic downloads should be allowed")
	}
}

func TestConcurrentConfiguration(t *testing.T) {
	u := dazzleupdater.UpdaterInstance()
	s := dazzleupdater.ReleaseIndexSourceInstance()
	t.Cleanup(func() { s.SetURL("") })
	var workers sync.WaitGroup
	for i := 0; i < 8; i++ {
		workers.Add(1)
		go func() {
			defer workers.Done()
			for j := 0; j < 100; j++ {
				s.SetURL("https://例子.example/更新.json")
				if got := s.URL(); got != "https://例子.example/更新.json" {
					t.Errorf("concurrent URL = %q", got)
				}
				_ = u.DownloadProgress()
			}
		}()
	}
	workers.Wait()
}
