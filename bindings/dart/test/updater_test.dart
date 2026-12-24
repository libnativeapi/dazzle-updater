import 'package:dazzle_updater/dazzle_updater.dart';
import 'package:test/test.dart';

void main() {
  test('the update window accent colour round-trips and resets', () {
    final ui = UpdaterUI.instance;
    ui.accentColor = '#7C3AED';
    expect(ui.accentColor, '#7C3AED');
    ui.accentColor = null;
    expect(ui.accentColor, isNull);
  });

  test('the update window background colour round-trips and resets', () {
    final ui = UpdaterUI.instance;
    expect(ui.backgroundColor, isNull);
    ui.backgroundColor = '#1E1E2E';
    expect(ui.backgroundColor, '#1E1E2E');
    ui.backgroundColor = 'invalid';
    expect(ui.backgroundColor, '#1E1E2E');
    ui.backgroundColor = null;
    expect(ui.backgroundColor, isNull);
  });

  test('the source defaults to the release index and round-trips', () {
    final updater = Updater.instance;
    updater.source = null;
    expect(updater.source, 'release-index');

    updater.source = 'appcast';
    expect(updater.source, 'appcast');

    updater.source = null;
    expect(updater.source, 'release-index');
  });

  test('the release index url sets, clears and round-trips non-ASCII text', () {
    final source = ReleaseIndexSource.instance;
    source.url = 'https://example.com/myapp/releases.json';
    expect(source.url, 'https://example.com/myapp/releases.json');

    source.url = 'https://例子.example/更新.json';
    expect(source.url, 'https://例子.example/更新.json');

    source.url = null;
    expect(source.url, isNull);
  });

  test('the current version and the public key round-trip', () {
    final updater = Updater.instance;
    updater.currentVersion = '1.4.0';
    expect(updater.currentVersion, '1.4.0');

    updater.publicKey = '11qYAYKxCrfVS/7TyWQHOg7hcvPapiMlrwIaaPcHURo=';
    expect(updater.publicKey, '11qYAYKxCrfVS/7TyWQHOg7hcvPapiMlrwIaaPcHURo=');
  });

  test('the actions refuse to run out of order, with a stable code', () {
    final updater = Updater.instance;
    expect(updater.isUpdateAvailable, isFalse);

    expect(updater.downloadUpdate(), isFalse);
    expect(updater.errorCode, 'no-update');

    expect(updater.installUpdate(), isFalse);
    expect(updater.errorCode, 'no-update');

    expect(updater.openUpdateStore(), isFalse);
    expect(updater.errorCode, 'no-update');
  });

  test('channel, distribution, store target and acceptLanguage round-trip', () {
    final updater = Updater.instance;
    final source = ReleaseIndexSource.instance;

    updater.channel = null;
    expect(updater.channel, 'stable');
    updater.channel = 'beta';
    expect(updater.channel, 'beta');
    updater.channel = null;
    expect(updater.channel, 'stable');

    updater.distribution = null;
    expect(updater.distribution, 'standalone');
    updater.distribution = 'appstore';
    expect(updater.distribution, 'appstore');
    updater.distribution = null;
    expect(updater.distribution, 'standalone');

    updater.storeAppId = '6448123456';
    expect(updater.storeAppId, '6448123456');
    updater.storeAppId = null;
    expect(updater.storeAppId, isNull);

    updater.storeUrl = 'https://apps.apple.com/app/id6448123456';
    expect(updater.storeUrl, 'https://apps.apple.com/app/id6448123456');
    updater.storeUrl = null;
    expect(updater.storeUrl, isNull);

    source.acceptLanguage = 'zh-Hans';
    expect(source.acceptLanguage, 'zh-Hans');
    source.acceptLanguage = 'en-US\r\nBad: 1';
    expect(source.acceptLanguage, 'zh-Hans');
    source.acceptLanguage = null;
    expect(source.acceptLanguage, isNull);
  });

  test('an unknown source and an empty url fail the check', () {
    final updater = Updater.instance;
    updater.source = 'nope';
    expect(updater.checkForUpdates(), isFalse);
    expect(updater.errorCode, 'unknown-source');

    updater.source = null;
    ReleaseIndexSource.instance.url = null;
    expect(updater.checkForUpdates(), isFalse);
    expect(updater.errorCode, 'invalid-index');
  });
}
