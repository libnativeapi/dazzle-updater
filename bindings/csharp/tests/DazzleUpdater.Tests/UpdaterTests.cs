using Xunit;

namespace DazzleUpdater.Tests;

public class UpdaterTests
{
    [Fact]
    public void AccentColorRoundTripsAndResets()
    {
        var ui = UpdaterUI.Instance;
        ui.AccentColor = "#7C3AED";
        Assert.Equal("#7C3AED", ui.AccentColor);
        ui.AccentColor = null;
        Assert.Null(ui.AccentColor);
    }

    [Fact]
    public void AppearanceRoundTripsAndResets()
    {
        var ui = UpdaterUI.Instance;
        Assert.Equal("system", ui.Appearance);
        ui.Appearance = "dark";
        Assert.Equal("dark", ui.Appearance);
        ui.Appearance = "invalid";
        Assert.Equal("dark", ui.Appearance);
        ui.Appearance = "light";
        Assert.Equal("light", ui.Appearance);
        ui.Appearance = null;
        Assert.Equal("system", ui.Appearance);
    }

    [Fact]
    public void BackgroundColorRoundTripsAndResets()
    {
        var ui = UpdaterUI.Instance;
        Assert.Null(ui.BackgroundColor);
        ui.BackgroundColor = "#1E1E2E";
        Assert.Equal("#1E1E2E", ui.BackgroundColor);
        ui.BackgroundColor = "invalid";
        Assert.Equal("#1E1E2E", ui.BackgroundColor);
        ui.BackgroundColor = null;
        Assert.Null(ui.BackgroundColor);
    }

    [Fact]
    public void SourceDefaultsToTheReleaseIndexAndRoundTrips()
    {
        var updater = Updater.Instance;
        updater.Source = null;
        Assert.Equal("release-index", updater.Source);

        updater.Source = "appcast";
        Assert.Equal("appcast", updater.Source);

        updater.Source = null;
        Assert.Equal("release-index", updater.Source);
    }

    [Fact]
    public void ReleaseIndexUrlSetsClearsAndRoundTripsNonAsciiText()
    {
        var source = ReleaseIndexSource.Instance;
        source.Url = "https://example.com/myapp/releases.json";
        Assert.Equal("https://example.com/myapp/releases.json", source.Url);

        source.Url = "https://例子.example/更新.json";
        Assert.Equal("https://例子.example/更新.json", source.Url);

        source.Url = null;
        Assert.Null(source.Url);
    }

    [Fact]
    public void CurrentVersionAndPublicKeyRoundTrip()
    {
        var updater = Updater.Instance;
        updater.CurrentVersion = "1.4.0";
        Assert.Equal("1.4.0", updater.CurrentVersion);

        updater.PublicKey = "11qYAYKxCrfVS/7TyWQHOg7hcvPapiMlrwIaaPcHURo=";
        Assert.Equal("11qYAYKxCrfVS/7TyWQHOg7hcvPapiMlrwIaaPcHURo=", updater.PublicKey);
    }

    [Fact]
    public void ActionsRefuseToRunOutOfOrderWithAStableCode()
    {
        var updater = Updater.Instance;
        Assert.False(updater.IsUpdateAvailable);

        Assert.False(updater.DownloadUpdate());
        Assert.Equal("no-update", updater.ErrorCode);

        Assert.False(updater.InstallUpdate());
        Assert.Equal("no-update", updater.ErrorCode);

        Assert.False(updater.OpenUpdateStore());
        Assert.Equal("no-update", updater.ErrorCode);
    }

    [Fact]
    public void ChannelDistributionStoreAndAcceptLanguageRoundTrip()
    {
        var updater = Updater.Instance;
        var source = ReleaseIndexSource.Instance;

        updater.Channel = null;
        Assert.Equal("stable", updater.Channel);
        updater.Channel = "beta";
        Assert.Equal("beta", updater.Channel);
        updater.Channel = null;

        updater.Distribution = null;
        Assert.Equal("standalone", updater.Distribution);
        updater.Distribution = "msstore";
        Assert.Equal("msstore", updater.Distribution);
        updater.Distribution = null;

        updater.StoreAppId = "9NBLGGH4NNS1";
        Assert.Equal("9NBLGGH4NNS1", updater.StoreAppId);
        updater.StoreAppId = null;
        Assert.Null(updater.StoreAppId);

        updater.StoreUrl = "https://apps.microsoft.com/detail/9NBLGGH4NNS1";
        Assert.Equal("https://apps.microsoft.com/detail/9NBLGGH4NNS1", updater.StoreUrl);
        updater.StoreUrl = null;
        Assert.Null(updater.StoreUrl);

        source.AcceptLanguage = "zh-Hans";
        Assert.Equal("zh-Hans", source.AcceptLanguage);
        source.AcceptLanguage = "en-US\r\nInjected: 1";
        Assert.Equal("zh-Hans", source.AcceptLanguage);
        source.AcceptLanguage = null;
        Assert.Null(source.AcceptLanguage);
    }

    [Fact]
    public void AnUnknownSourceFailsTheCheck()
    {
        var updater = Updater.Instance;
        updater.Source = "nope";
        Assert.False(updater.CheckForUpdates());
        Assert.Equal("unknown-source", updater.ErrorCode);
        Assert.False(string.IsNullOrEmpty(updater.ErrorMessage));

        updater.Source = null;
        // This assertion exercises the missing index, so give the singleton a valid
        // version explicitly instead of depending on another test having set it.
        updater.CurrentVersion = "1.0.0";
        ReleaseIndexSource.Instance.Url = null;
        Assert.False(updater.CheckForUpdates());
        Assert.Equal("invalid-index", updater.ErrorCode);
    }
}
