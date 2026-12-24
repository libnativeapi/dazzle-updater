use dazzle_updater::{ReleaseIndexSource, Updater, UpdaterUI};

#[test]
fn accent_color_round_trips_and_resets() {
    let ui = UpdaterUI::instance();
    ui.set_accent_color("#7C3AED");
    assert_eq!(ui.accent_color().as_deref(), Some("#7C3AED"));
    ui.set_accent_color("");
    assert_eq!(ui.accent_color(), None);
}

#[test]
fn appearance_round_trips_and_resets() {
    let ui = UpdaterUI::instance();
    assert_eq!(ui.appearance().as_deref(), Some("system"));
    ui.set_appearance("dark");
    assert_eq!(ui.appearance().as_deref(), Some("dark"));
    ui.set_appearance("invalid");
    assert_eq!(ui.appearance().as_deref(), Some("dark"));
    ui.set_appearance("light");
    assert_eq!(ui.appearance().as_deref(), Some("light"));
    ui.set_appearance("");
    assert_eq!(ui.appearance().as_deref(), Some("system"));
}

#[test]
fn background_color_round_trips_and_resets() {
    let ui = UpdaterUI::instance();
    assert_eq!(ui.background_color(), None);
    ui.set_background_color("#1E1E2E");
    assert_eq!(ui.background_color().as_deref(), Some("#1E1E2E"));
    ui.set_background_color("invalid");
    assert_eq!(ui.background_color().as_deref(), Some("#1E1E2E"));
    ui.set_background_color("");
    assert_eq!(ui.background_color(), None);
}

// Updater and ReleaseIndexSource are process-wide and tests run in parallel, so every
// check that mutates them lives in this one test.
#[test]
fn configuration_round_trips_and_the_actions_keep_their_order() {
    let updater = Updater::instance();
    let source = ReleaseIndexSource::instance();

    // The source defaults to the release index.
    updater.set_source("");
    assert_eq!(updater.source().as_deref(), Some("release-index"));
    updater.set_source("appcast");
    assert_eq!(updater.source().as_deref(), Some("appcast"));
    updater.set_source("");
    assert_eq!(updater.source().as_deref(), Some("release-index"));

    // The address lives on the source, not on Updater.
    source.set_url("https://example.com/myapp/releases.json");
    assert_eq!(
        source.url().as_deref(),
        Some("https://example.com/myapp/releases.json")
    );
    source.set_url("https://例子.example/更新.json");
    assert_eq!(
        source.url().as_deref(),
        Some("https://例子.example/更新.json")
    );
    source.set_url("");
    assert_eq!(source.url(), None);

    updater.set_current_version("1.4.0");
    assert_eq!(updater.current_version().as_deref(), Some("1.4.0"));

    updater.set_public_key("11qYAYKxCrfVS/7TyWQHOg7hcvPapiMlrwIaaPcHURo=");
    assert_eq!(
        updater.public_key().as_deref(),
        Some("11qYAYKxCrfVS/7TyWQHOg7hcvPapiMlrwIaaPcHURo=")
    );

    // Channel, distribution, store target, and Accept-Language round-trip and reset.
    updater.set_channel("");
    assert_eq!(updater.channel().as_deref(), Some("stable"));
    updater.set_channel("beta");
    assert_eq!(updater.channel().as_deref(), Some("beta"));
    updater.set_channel("");
    assert_eq!(updater.channel().as_deref(), Some("stable"));

    updater.set_distribution("");
    assert_eq!(updater.distribution().as_deref(), Some("standalone"));
    updater.set_distribution("testflight");
    assert_eq!(updater.distribution().as_deref(), Some("testflight"));
    updater.set_distribution("");
    assert_eq!(updater.distribution().as_deref(), Some("standalone"));

    updater.set_store_app_id("6448123456");
    assert_eq!(updater.store_app_id().as_deref(), Some("6448123456"));
    updater.set_store_app_id("");
    assert_eq!(updater.store_app_id(), None);

    updater.set_store_url("https://apps.apple.com/app/id6448123456");
    assert_eq!(
        updater.store_url().as_deref(),
        Some("https://apps.apple.com/app/id6448123456")
    );
    updater.set_store_url("");
    assert_eq!(updater.store_url(), None);

    source.set_accept_language("zh-Hans");
    assert_eq!(source.accept_language().as_deref(), Some("zh-Hans"));
    source.set_accept_language("en-US\r\nBad: 1");
    assert_eq!(source.accept_language().as_deref(), Some("zh-Hans"));
    source.set_accept_language("");
    assert_eq!(source.accept_language(), None);

    // Nothing was checked yet, so the actions that need a result refuse to run.
    assert!(!updater.is_update_available());
    assert!(!updater.download_update());
    assert_eq!(updater.error_code().as_deref(), Some("no-update"));
    assert!(!updater.install_update());
    assert_eq!(updater.error_code().as_deref(), Some("no-update"));
    assert!(!updater.open_update_store());
    assert_eq!(updater.error_code().as_deref(), Some("no-update"));

    // A source that is not registered fails the check.
    updater.set_source("nope");
    assert!(!updater.check_for_updates());
    assert_eq!(updater.error_code().as_deref(), Some("unknown-source"));
    assert!(!updater.error_message().unwrap().is_empty());

    // With no address set, the registered source fails without touching the network.
    updater.set_source("");
    assert!(!updater.check_for_updates());
    assert_eq!(updater.error_code().as_deref(), Some("invalid-index"));
}
