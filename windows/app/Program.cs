using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.Globalization;
using System.IO;
using System.Net;
using System.Net.Http;
using System.Net.Http.Headers;
using System.Net.Sockets;
using System.Reflection;
using System.Text;
using System.Threading;
using System.Threading.Tasks;
using System.Windows.Forms;
using Microsoft.Win32;

namespace LabelStation.Monitor;

internal static class Program
{
    [STAThread]
    private static void Main()
    {
        using var singleInstance = new Mutex(true, @"Local\LabelStationMonitorSingleInstance", out bool createdNew);
        if (!createdNew)
        {
            return;
        }

        Application.EnableVisualStyles();
        Application.SetCompatibleTextRenderingDefault(false);
        using var context = new MonitorContext();
        Application.Run(context);
    }
}

internal enum StatusKind
{
    Checking,
    Ok,
    Disconnected,
    Unreachable,
    HttpError,
    BadResponse,
}

internal enum IconState
{
    Error,
    Ok,
    Checking,
}

internal sealed class Settings
{
    public const int DefaultPort = 80;
    public const int DefaultIntervalSeconds = 5;
    public const int MinIntervalSeconds = 1;
    public const int MaxIntervalSeconds = 3600;
    public const int MaxHostLength = 253;

    public string Host { get; set; } = "labelstation.local";
    public int Port { get; set; } = DefaultPort;
    public int IntervalSeconds { get; set; } = DefaultIntervalSeconds;
    public bool Autostart { get; set; } = true;

    public Settings Clone() => new Settings
    {
        Host = Host,
        Port = Port,
        IntervalSeconds = IntervalSeconds,
        Autostart = Autostart,
    };
}

internal sealed class StatusInfo
{
    public StatusKind Kind { get; }
    public string Title { get; }
    public string Detail { get; }
    public DateTime? LastCheck { get; }

    public StatusInfo(StatusKind kind, string title, string detail, DateTime? lastCheck)
    {
        Kind = kind;
        Title = title;
        Detail = detail;
        LastCheck = lastCheck;
    }
}

internal sealed class CheckResult
{
    public StatusKind Kind { get; }
    public string Title { get; }
    public string Detail { get; }

    public CheckResult(StatusKind kind, string title, string detail)
    {
        Kind = kind;
        Title = title;
        Detail = detail;
    }

    public StatusInfo ToStatus(DateTime now) => new StatusInfo(Kind, Title, Detail, now);
}

internal static class AppIcons
{
    public static Dictionary<IconState, Icon> LoadAll()
    {
        Size smallIconSize = SystemInformation.SmallIconSize;
        return new Dictionary<IconState, Icon>
        {
            [IconState.Error] = Load("labelstation_monitor_error.ico", smallIconSize),
            [IconState.Ok] = Load("labelstation_monitor.ico", smallIconSize),
            [IconState.Checking] = Load("labelstation_monitor_checking.ico", smallIconSize),
        };
    }

    private static Icon Load(string resourceName, Size size)
    {
        Assembly assembly = Assembly.GetExecutingAssembly();
        using Stream stream = assembly.GetManifestResourceStream(resourceName)
            ?? throw new InvalidOperationException($"Embedded icon '{resourceName}' was not found.");
        return new Icon(stream, size.Width, size.Height);
    }
}

internal static class SettingsStore
{
    private const string ConfigKey = @"Software\LabelStation\Monitor";
    private const string RunKey = @"Software\Microsoft\Windows\CurrentVersion\Run";
    private const string RunValue = "LabelStationMonitor";

    public static bool TryNormalizeHost(string input, out string host)
    {
        host = string.Empty;
        if (string.IsNullOrWhiteSpace(input))
        {
            return false;
        }

        string value = input.Trim();
        if (value.StartsWith("http://", StringComparison.OrdinalIgnoreCase))
        {
            value = value.Substring(7).Trim();
        }

        value = value.TrimEnd('/');
        if (value.Length == 0 || value.Length > Settings.MaxHostLength)
        {
            return false;
        }

        foreach (char ch in value)
        {
            if (ch <= 0x20 || ch == 0x7f || ch == '/' || ch == '\\' || ch == ':' ||
                ch == '?' || ch == '#' || ch == '@')
            {
                return false;
            }
        }

        if (Uri.CheckHostName(value) == UriHostNameType.Unknown)
        {
            return false;
        }

        host = value;
        return true;
    }

    public static bool TryParseIntRange(string text, int minValue, int maxValue, out int value)
    {
        value = 0;
        if (string.IsNullOrWhiteSpace(text))
        {
            return false;
        }

        long parsed = 0;
        foreach (char ch in text.Trim())
        {
            if (ch < '0' || ch > '9')
            {
                return false;
            }

            parsed = parsed * 10 + (ch - '0');
            if (parsed > maxValue)
            {
                return false;
            }
        }

        if (parsed < minValue)
        {
            return false;
        }

        value = (int)parsed;
        return true;
    }

    public static Settings Load(out bool firstRun)
    {
        var settings = new Settings();
        firstRun = true;

        try
        {
            using RegistryKey key = Registry.CurrentUser.OpenSubKey(ConfigKey);
            if (key == null)
            {
                return settings;
            }

            firstRun = false;

            if (key.GetValue("Host") is string rawHost && TryNormalizeHost(rawHost, out string host))
            {
                settings.Host = host;
            }

            if (key.GetValue("Port") is int port && port >= 1 && port <= 65535)
            {
                settings.Port = port;
            }

            if (key.GetValue("PollIntervalSeconds") is int interval &&
                interval >= Settings.MinIntervalSeconds && interval <= Settings.MaxIntervalSeconds)
            {
                settings.IntervalSeconds = interval;
            }

            if (key.GetValue("Autostart") is int autostart)
            {
                settings.Autostart = autostart != 0;
            }
        }
        catch (Exception)
        {
            // A damaged or inaccessible settings key falls back to defaults.
        }

        return settings;
    }

    public static bool Save(Settings settings, out string error)
    {
        Settings previous = Load(out bool hadConfig);
        if (!SyncAutostart(settings.Autostart, out error))
        {
            return false;
        }

        try
        {
            using RegistryKey key = Registry.CurrentUser.CreateSubKey(ConfigKey, writable: true);
            key.SetValue("Host", settings.Host, RegistryValueKind.String);
            key.SetValue("Port", settings.Port, RegistryValueKind.DWord);
            key.SetValue("PollIntervalSeconds", settings.IntervalSeconds, RegistryValueKind.DWord);
            key.SetValue("Autostart", settings.Autostart ? 1 : 0, RegistryValueKind.DWord);
        }
        catch (Exception ex)
        {
            if (hadConfig)
            {
                SyncAutostart(previous.Autostart, out _);
            }
            else
            {
                try
                {
                    using RegistryKey? runKey = Registry.CurrentUser.OpenSubKey(RunKey, writable: true);
                    runKey?.DeleteValue(RunValue, throwOnMissingValue: false);
                }
                catch (Exception)
                {
                }
            }

            error = $"Could not write the LabelStation Monitor settings: {ex.Message}";
            return false;
        }

        error = string.Empty;
        return true;
    }

    public static bool SyncAutostart(bool enable, out string error)
    {
        error = string.Empty;
        try
        {
            if (!enable)
            {
                using RegistryKey runKey = Registry.CurrentUser.OpenSubKey(RunKey, writable: true);
                runKey?.DeleteValue(RunValue, throwOnMissingValue: false);
                return true;
            }

            string? executable = Assembly.GetEntryAssembly()?.Location;
            if (string.IsNullOrEmpty(executable))
            {
                error = "Could not determine the path to this executable.";
                return false;
            }

            using RegistryKey key = Registry.CurrentUser.CreateSubKey(RunKey, writable: true);
            key.SetValue(RunValue, $"\"{executable}\"", RegistryValueKind.String);
            return true;
        }
        catch (Exception ex)
        {
            error = $"Could not update the Windows autostart entry: {ex.Message}";
            return false;
        }
    }
}

internal sealed class LabelStationClient : IDisposable
{
    private const int MaxBodyBytes = 4095;
    private const string ConnectedKey = "connected";

    private readonly HttpClient _http;

    public LabelStationClient()
    {
        var handler = new HttpClientHandler
        {
            UseCookies = false,
            UseProxy = false,
            AutomaticDecompression = DecompressionMethods.None,
        };
        _http = new HttpClient(handler, disposeHandler: true)
        {
            Timeout = Timeout.InfiniteTimeSpan,
        };
    }

    public async Task<CheckResult> CheckAsync(Settings settings, CancellationToken appToken)
    {
        using var timeoutCts = CancellationTokenSource.CreateLinkedTokenSource(appToken);
        timeoutCts.CancelAfter(TimeSpan.FromSeconds(5));

        try
        {
            string url = $"http://{settings.Host}:{settings.Port}/peetouch/status";
            using var request = new HttpRequestMessage(HttpMethod.Get, url);
            request.Headers.TryAddWithoutValidation("Accept", "application/json");
            request.Headers.CacheControl = new CacheControlHeaderValue { NoCache = true };

            using HttpResponseMessage response = await _http.SendAsync(
                request,
                HttpCompletionOption.ResponseHeadersRead,
                timeoutCts.Token).ConfigureAwait(false);

            byte[] body = new byte[MaxBodyBytes + 1];
            int length = 0;
            bool truncated = false;
            using (Stream stream = await response.Content.ReadAsStreamAsync().ConfigureAwait(false))
            {
                while (length < MaxBodyBytes)
                {
                    int read = await stream.ReadAsync(
                        body,
                        length,
                        MaxBodyBytes - length,
                        timeoutCts.Token).ConfigureAwait(false);
                    if (read == 0)
                    {
                        break;
                    }

                    length += read;
                }

                if (length >= MaxBodyBytes)
                {
                    int extra = await stream.ReadAsync(
                        body,
                        MaxBodyBytes,
                        1,
                        timeoutCts.Token).ConfigureAwait(false);
                    truncated = extra > 0;
                }
            }

            return EvaluateResponse((int)response.StatusCode, body, length, truncated);
        }
        catch (OperationCanceledException) when (appToken.IsCancellationRequested)
        {
            throw;
        }
        catch (OperationCanceledException)
        {
            return new CheckResult(StatusKind.Unreachable, "LabelStation unreachable", "timed out");
        }
        catch (HttpRequestException ex)
        {
            return new CheckResult(StatusKind.Unreachable, "LabelStation unreachable", Describe(ex));
        }
        catch (Exception ex)
        {
            return new CheckResult(StatusKind.Unreachable, "LabelStation unreachable", Describe(ex));
        }
    }

    public void Dispose() => _http.Dispose();

    private static CheckResult EvaluateResponse(int httpStatus, byte[] body, int length, bool truncated)
    {
        if (httpStatus == 200)
        {
            bool parsed = TryFindConnected(body, length, out bool connected);
            if (!truncated && parsed && connected)
            {
                return new CheckResult(StatusKind.Ok, "LabelStation: OK", string.Empty);
            }

            if (!truncated && parsed)
            {
                return new CheckResult(StatusKind.Disconnected, "Printer not connected", "HTTP 200");
            }

            string detail = truncated ? "HTTP 200, response too large" : "HTTP 200, unexpected JSON";
            return new CheckResult(StatusKind.BadResponse, "Bad response from LabelStation", detail);
        }

        switch (httpStatus)
        {
            case 503:
                return new CheckResult(StatusKind.Disconnected, "Printer not connected", "HTTP 503");
            case 504:
                return new CheckResult(StatusKind.HttpError, "Printer busy or timed out", "HTTP 504");
            case 502:
                return new CheckResult(StatusKind.HttpError, "Printer communication failed", "HTTP 502");
            case 400:
                return new CheckResult(StatusKind.BadResponse, "Bad response from LabelStation", "HTTP 400");
            default:
                return new CheckResult(
                    StatusKind.BadResponse,
                    "Unexpected response from LabelStation",
                    $"HTTP {httpStatus}");
        }
    }

    private static bool TryFindConnected(byte[] body, int length, out bool connected)
    {
        connected = false;
        byte[] key = Encoding.ASCII.GetBytes(ConnectedKey);
        for (int i = 0; i + key.Length + 2 <= length; i++)
        {
            if (body[i] != (byte)'"' || !Matches(body, i + 1, key))
            {
                continue;
            }

            if (body[i + 1 + key.Length] != (byte)'"')
            {
                continue;
            }

            int j = i + key.Length + 2;
            while (j < length && IsJsonWhitespace(body[j]))
            {
                j++;
            }

            if (j >= length || body[j] != (byte)':')
            {
                continue;
            }

            j++;
            while (j < length && IsJsonWhitespace(body[j]))
            {
                j++;
            }

            if (Matches(body, j, new byte[] { (byte)'t', (byte)'r', (byte)'u', (byte)'e' }) &&
                IsJsonValueEnd(body, length, j + 4))
            {
                connected = true;
                return true;
            }

            if (Matches(body, j, new byte[] { (byte)'f', (byte)'a', (byte)'l', (byte)'s', (byte)'e' }) &&
                IsJsonValueEnd(body, length, j + 5))
            {
                connected = false;
                return true;
            }

            return false;
        }

        return false;
    }

    private static bool Matches(byte[] body, int offset, byte[] value)
    {
        if (offset < 0 || offset + value.Length > body.Length)
        {
            return false;
        }

        for (int i = 0; i < value.Length; i++)
        {
            if (body[offset + i] != value[i])
            {
                return false;
            }
        }

        return true;
    }

    private static bool IsJsonWhitespace(byte value) =>
        value == (byte)' ' || value == (byte)'\t' || value == (byte)'\r' || value == (byte)'\n';

    private static bool IsJsonValueEnd(byte[] body, int length, int position)
    {
        if (position >= length)
        {
            return true;
        }

        byte value = body[position];
        return value == (byte)',' || value == (byte)'}' || value == (byte)']' || IsJsonWhitespace(value);
    }

    private static string Describe(Exception exception)
    {
        for (Exception current = exception; current != null; current = current.InnerException)
        {
            if (current is SocketException socketException)
            {
                switch (socketException.SocketErrorCode)
                {
                    case SocketError.HostNotFound:
                    case SocketError.NoData:
                    case SocketError.TryAgain:
                        return "host name not found";
                    case SocketError.ConnectionRefused:
                        return "cannot connect";
                    case SocketError.TimedOut:
                        return "timed out";
                }
            }

            if (current is WebException webException)
            {
                switch (webException.Status)
                {
                    case WebExceptionStatus.NameResolutionFailure:
                    case WebExceptionStatus.ProxyNameResolutionFailure:
                        return "host name not found";
                    case WebExceptionStatus.ConnectFailure:
                        return "cannot connect";
                    case WebExceptionStatus.Timeout:
                        return "timed out";
                    case WebExceptionStatus.TrustFailure:
                    case WebExceptionStatus.SecureChannelFailure:
                        return "TLS failure";
                    case WebExceptionStatus.ServerProtocolViolation:
                        return "invalid HTTP response";
                }
            }
        }

        return exception.Message;
    }
}

internal sealed class SettingsForm : Form
{
    private const string AppName = "LabelStation Monitor";

    private readonly TextBox _host = new TextBox { MaxLength = 300 };
    private readonly TextBox _port = new TextBox { MaxLength = 10 };
    private readonly TextBox _interval = new TextBox { MaxLength = 10 };
    private readonly CheckBox _autostart = new CheckBox
    {
        AutoSize = true,
        Text = "Start LabelStation Monitor automatically when Windows starts",
    };

    public Settings? Result { get; private set; }

    public SettingsForm(Settings current, Icon icon)
    {
        Text = "LabelStation Monitor Settings";
        Font = new Font("Segoe UI", 9f);
        AutoScaleMode = AutoScaleMode.Dpi;
        AutoScaleDimensions = new SizeF(96f, 96f);
        ClientSize = new Size(460, 232);
        FormBorderStyle = FormBorderStyle.FixedDialog;
        MaximizeBox = false;
        MinimizeBox = false;
        ShowInTaskbar = false;
        StartPosition = FormStartPosition.CenterScreen;
        Icon = icon;

        var hostLabel = new Label
        {
            AutoSize = true,
            Location = new Point(14, 14),
            Text = "Host name or IP address:",
        };
        _host.Location = new Point(14, 32);
        _host.Size = new Size(432, 24);

        var hint = new Label
        {
            AutoSize = true,
            ForeColor = SystemColors.GrayText,
            Location = new Point(14, 59),
            Text = "Examples: labelstation.local, 192.168.1.50",
        };

        var portLabel = new Label
        {
            AutoSize = true,
            Location = new Point(14, 88),
            Text = "Port:",
        };
        _port.Location = new Point(14, 106);
        _port.Size = new Size(110, 24);

        var intervalLabel = new Label
        {
            AutoSize = true,
            Location = new Point(140, 88),
            Text = "Poll interval (seconds):",
        };
        _interval.Location = new Point(140, 106);
        _interval.Size = new Size(110, 24);

        _autostart.Location = new Point(14, 146);
        _autostart.Checked = current.Autostart;

        var saveButton = new Button
        {
            Location = new Point(270, 188),
            Size = new Size(84, 30),
            Text = "Save",
            DialogResult = DialogResult.None,
        };
        saveButton.Click += (_, _) => TrySave();

        var cancelButton = new Button
        {
            Location = new Point(362, 188),
            Size = new Size(84, 30),
            Text = "Cancel",
            DialogResult = DialogResult.Cancel,
        };

        AcceptButton = saveButton;
        CancelButton = cancelButton;

        Controls.AddRange(new Control[]
        {
            hostLabel,
            _host,
            hint,
            portLabel,
            _port,
            intervalLabel,
            _interval,
            _autostart,
            saveButton,
            cancelButton,
        });

        _host.Text = current.Host;
        _port.Text = current.Port.ToString(CultureInfo.InvariantCulture);
        _interval.Text = current.IntervalSeconds.ToString(CultureInfo.InvariantCulture);

        Shown += (_, _) =>
        {
            _host.Focus();
            _host.SelectAll();
        };
    }

    private void TrySave()
    {
        if (!SettingsStore.TryNormalizeHost(_host.Text, out string host))
        {
            MessageBox.Show(
                this,
                "Enter the LabelStation host name or IPv4 address only, for example:\n\n" +
                "labelstation.local\n192.168.1.50\n\n" +
                "Do not include http://, a port number, or a path.",
                AppName,
                MessageBoxButtons.OK,
                MessageBoxIcon.Warning);
            FocusAndSelect(_host);
            return;
        }

        if (!SettingsStore.TryParseIntRange(_port.Text, 1, 65535, out int port))
        {
            MessageBox.Show(
                this,
                "Port must be a number from 1 to 65535.",
                AppName,
                MessageBoxButtons.OK,
                MessageBoxIcon.Warning);
            FocusAndSelect(_port);
            return;
        }

        if (!SettingsStore.TryParseIntRange(
                _interval.Text,
                Settings.MinIntervalSeconds,
                Settings.MaxIntervalSeconds,
                out int interval))
        {
            MessageBox.Show(
                this,
                $"Poll interval must be a number from {Settings.MinIntervalSeconds} " +
                $"to {Settings.MaxIntervalSeconds} seconds.",
                AppName,
                MessageBoxButtons.OK,
                MessageBoxIcon.Warning);
            FocusAndSelect(_interval);
            return;
        }

        var settings = new Settings
        {
            Host = host,
            Port = port,
            IntervalSeconds = interval,
            Autostart = _autostart.Checked,
        };

        if (!SettingsStore.Save(settings, out string error))
        {
            MessageBox.Show(
                this,
                $"Could not save settings:\n{error}",
                AppName,
                MessageBoxButtons.OK,
                MessageBoxIcon.Error);
            return;
        }

        Result = settings;
        DialogResult = DialogResult.OK;
        Close();
    }

    private static void FocusAndSelect(TextBox textBox)
    {
        textBox.Focus();
        textBox.SelectAll();
    }
}

internal sealed class MonitorContext : ApplicationContext
{
    private const string AppName = "LabelStation Monitor";
    private const string CheckingTitle = "Checking LabelStation...";

    private readonly object _lock = new object();
    private readonly LabelStationClient _client = new LabelStationClient();
    private readonly CancellationTokenSource _cts = new CancellationTokenSource();
    private readonly SemaphoreSlim _wake = new SemaphoreSlim(0, 1);
    private readonly Control _invoker = new Control();
    private readonly Dictionary<IconState, Icon> _icons;
    private readonly NotifyIcon _notifyIcon;
    private readonly ContextMenuStrip _menu;
    private readonly ToolStripMenuItem _statusItem = new ToolStripMenuItem { Enabled = false };
    private readonly ToolStripMenuItem _lastCheckItem = new ToolStripMenuItem { Enabled = false };
    private readonly ToolStripMenuItem _targetItem = new ToolStripMenuItem { Enabled = false };

    private Settings _settings;
    private StatusInfo _status = new StatusInfo(StatusKind.Checking, CheckingTitle, string.Empty, null);
    private long _generation;
    private Task _pollTask = Task.CompletedTask;
    private SettingsForm? _settingsDialog;
    private bool _settingsDialogOpen;
    private bool _exitAfterDialog;
    private bool _cleanedUp;

    public MonitorContext()
    {
        _ = _invoker.Handle;

        _settings = SettingsStore.Load(out bool firstRun);
        _icons = AppIcons.LoadAll();

        _menu = BuildMenu();
        _notifyIcon = new NotifyIcon
        {
            ContextMenuStrip = _menu,
            Icon = _icons[IconState.Checking],
            Text = TruncateTooltip(AppName),
            Visible = true,
        };
        _notifyIcon.DoubleClick += (_, _) => OpenSettingsDialog();

        if (firstRun)
        {
            SettingsStore.Save(_settings, out _);
        }
        else
        {
            SettingsStore.SyncAutostart(_settings.Autostart, out _);
        }

        UpdateTrayState();
        _pollTask = Task.Run(() => RunPollingAsync(_cts.Token));
    }

    protected override void ExitThreadCore()
    {
        Cleanup();
        base.ExitThreadCore();
    }

    protected override void Dispose(bool disposing)
    {
        if (disposing)
        {
            Cleanup();
        }

        base.Dispose(disposing);
    }

    private ContextMenuStrip BuildMenu()
    {
        var menu = new ContextMenuStrip();
        menu.Items.AddRange(new ToolStripItem[]
        {
            _statusItem,
            _lastCheckItem,
            _targetItem,
            new ToolStripSeparator(),
            new ToolStripMenuItem("Check now", null, (_, _) => StartManualCheck()),
            new ToolStripMenuItem("Edit settings...", null, (_, _) => OpenSettingsDialog()),
            new ToolStripMenuItem("Open Web UI", null, (_, _) => OpenWebUi()),
            new ToolStripSeparator(),
            new ToolStripMenuItem("Exit", null, (_, _) => RequestExit()),
        });
        menu.Opening += (_, _) => UpdateMenuLabels();
        return menu;
    }

    private async Task RunPollingAsync(CancellationToken token)
    {
        try
        {
            while (!token.IsCancellationRequested)
            {
                Settings settings;
                long generation;
                lock (_lock)
                {
                    settings = _settings;
                    generation = _generation;
                }

                CheckResult result;
                try
                {
                    result = await _client.CheckAsync(settings, token).ConfigureAwait(false);
                }
                catch (OperationCanceledException)
                {
                    break;
                }
                catch (Exception ex)
                {
                    result = new CheckResult(StatusKind.Unreachable, "LabelStation unreachable", ex.Message);
                }

                bool applied = false;
                lock (_lock)
                {
                    if (generation == _generation)
                    {
                        _status = result.ToStatus(DateTime.Now);
                        applied = true;
                    }
                }

                if (applied)
                {
                    PostToUi(UpdateTrayState);
                }

                int interval;
                lock (_lock)
                {
                    interval = _settings.IntervalSeconds;
                }

                try
                {
                    await _wake.WaitAsync(TimeSpan.FromSeconds(interval), token).ConfigureAwait(false);
                }
                catch (OperationCanceledException)
                {
                    break;
                }
            }
        }
        catch (OperationCanceledException)
        {
        }
        catch (Exception)
        {
        }
    }

    private void PostToUi(Action action)
    {
        if (!_invoker.IsHandleCreated || _invoker.IsDisposed)
        {
            return;
        }

        try
        {
            _invoker.BeginInvoke(action);
        }
        catch (ObjectDisposedException)
        {
        }
        catch (InvalidOperationException)
        {
        }
    }

    private void SignalWake()
    {
        if (_wake.CurrentCount == 0)
        {
            try
            {
                _wake.Release();
            }
            catch (SemaphoreFullException)
            {
            }
        }
    }

    private void UpdateTrayState()
    {
        if (_cleanedUp)
        {
            return;
        }

        StatusInfo status;
        Settings settings;
        lock (_lock)
        {
            status = _status;
            settings = _settings;
        }

        IconState iconState;
        switch (status.Kind)
        {
            case StatusKind.Ok:
                iconState = IconState.Ok;
                break;
            case StatusKind.Checking:
                iconState = IconState.Checking;
                break;
            default:
                iconState = IconState.Error;
                break;
        }

        _notifyIcon.Icon = _icons[iconState];

        string statusLine = FormatStatusLine(status);
        string timeText = status.LastCheck is DateTime lastCheck
            ? lastCheck.ToString("HH:mm:ss", CultureInfo.InvariantCulture)
            : "never";
        _notifyIcon.Text = TruncateTooltip($"{statusLine}\nLast check: {timeText}");
        UpdateMenuLabels();
    }

    private void UpdateMenuLabels()
    {
        if (_cleanedUp)
        {
            return;
        }

        StatusInfo status;
        Settings settings;
        lock (_lock)
        {
            status = _status;
            settings = _settings;
        }

        _statusItem.Text = FormatStatusLine(status);
        if (status.LastCheck is DateTime lastCheck)
        {
            _lastCheckItem.Text = "Last check: " +
                lastCheck.ToString("yyyy-MM-dd HH:mm:ss", CultureInfo.InvariantCulture);
        }
        else
        {
            _lastCheckItem.Text = "Last check: never";
        }

        _targetItem.Text = $"Target: {settings.Host}:{settings.Port}";
    }

    private static string FormatStatusLine(StatusInfo status) =>
        string.IsNullOrEmpty(status.Detail) ? status.Title : $"{status.Title} ({status.Detail})";

    private static string TruncateTooltip(string text) =>
        text.Length <= 63 ? text : text.Substring(0, 63);

    private void StartManualCheck()
    {
        if (_cleanedUp)
        {
            return;
        }

        lock (_lock)
        {
            _status = new StatusInfo(StatusKind.Checking, CheckingTitle, string.Empty, null);
            _generation++;
        }

        UpdateTrayState();
        SignalWake();
    }

    private void ApplyNewSettings(Settings settings)
    {
        if (_cleanedUp)
        {
            return;
        }

        lock (_lock)
        {
            _settings = settings.Clone();
            _status = new StatusInfo(StatusKind.Checking, CheckingTitle, string.Empty, null);
            _generation++;
        }

        UpdateTrayState();
        SignalWake();
    }

    private void OpenSettingsDialog()
    {
        if (_settingsDialogOpen || _cleanedUp)
        {
            return;
        }

        _settingsDialogOpen = true;
        try
        {
            Settings current;
            lock (_lock)
            {
                current = _settings.Clone();
            }

            using var dialogIcon = (Icon)_icons[IconState.Ok].Clone();
            using var dialog = new SettingsForm(current, dialogIcon);
            _settingsDialog = dialog;
            if (dialog.ShowDialog() == DialogResult.OK && dialog.Result != null)
            {
                ApplyNewSettings(dialog.Result);
            }
        }
        finally
        {
            _settingsDialog = null;
            _settingsDialogOpen = false;
        }

        if (_exitAfterDialog)
        {
            _exitAfterDialog = false;
            ExitThread();
        }
    }

    private void RequestExit()
    {
        if (_cleanedUp)
        {
            return;
        }

        if (_settingsDialogOpen && _settingsDialog != null)
        {
            _exitAfterDialog = true;
            _settingsDialog.DialogResult = DialogResult.Cancel;
            _settingsDialog.Close();
            return;
        }

        try
        {
            _invoker.BeginInvoke((Action)ExitThread);
        }
        catch (ObjectDisposedException)
        {
            ExitThread();
        }
        catch (InvalidOperationException)
        {
            ExitThread();
        }
    }

    private void OpenWebUi()
    {
        if (_cleanedUp)
        {
            return;
        }

        Settings settings;
        lock (_lock)
        {
            settings = _settings.Clone();
        }

        string url = settings.Port == 80
            ? $"http://{settings.Host}/"
            : $"http://{settings.Host}:{settings.Port}/";

        try
        {
            Process.Start(new ProcessStartInfo(url)
            {
                UseShellExecute = true,
            });
        }
        catch (Exception)
        {
            MessageBox.Show(
                $"Could not open the LabelStation web interface:\n{url}",
                AppName,
                MessageBoxButtons.OK,
                MessageBoxIcon.Error);
        }
    }

    private void Cleanup()
    {
        if (_cleanedUp)
        {
            return;
        }

        _cleanedUp = true;
        _cts.Cancel();
        SignalWake();
        try
        {
            _pollTask.Wait(TimeSpan.FromSeconds(6));
        }
        catch (AggregateException)
        {
        }

        _notifyIcon.Visible = false;
        _notifyIcon.Dispose();
        _menu.Dispose();
        foreach (Icon icon in _icons.Values)
        {
            icon.Dispose();
        }

        _icons.Clear();
        _client.Dispose();
        _invoker.Dispose();
        _wake.Dispose();
        _cts.Dispose();
    }
}
