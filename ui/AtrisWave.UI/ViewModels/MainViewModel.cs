using System.Collections.ObjectModel;
using System.ComponentModel;
using System.Diagnostics;
using System.IO;
using System.Reflection;
using System.Text.Json;
using System.Windows;
using System.Windows.Threading;
using AtrisWave.Core.Automation;
using AtrisWave.Core.Dsp;
using AtrisWave.Core.Ipc;
using AtrisWave.Core.Models;
using AtrisWave.Core.Plugins;
using AtrisWave.Core.Services;
using AtrisWave.UI.Services;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using Microsoft.Win32;

namespace AtrisWave.UI.ViewModels;

public sealed partial class MainViewModel : ObservableObject, IDisposable
{
    private readonly SharedMemoryTelemetryReader _telemetryReader = new();
    private readonly EnginePipeClient _pipeClient = new();
    private readonly EngineProcessManager _processManager = new();
    private readonly AppSettingsService _settingsService = new();
    private readonly StartupRegistrationService _startupService = new();
    private readonly AppSettings _appSettings;
    private readonly LocalAutomationServer _rpcServer;
    private readonly ChannelMeterFrame[] _channelBuffer = new ChannelMeterFrame[TelemetryConstants.MaxChannels];
    private readonly ChannelMeterFrame[] _busBuffer = new ChannelMeterFrame[TelemetryConstants.MaxBuses];
    public float[] SpectrumDb { get; } = new float[TelemetryConstants.SpectrumBins];

    private readonly DispatcherTimer _telemetryTimer;
    private readonly DispatcherTimer _sessionPollTimer;
    private readonly DispatcherTimer _micDspDebounceTimer;
    private readonly DispatcherTimer _mixDebounceTimer;
    private readonly HashSet<uint> _pendingChannelMixIds = [];
    private readonly HashSet<uint> _pendingChannelFullDspIds = [];
    private readonly HashSet<string> _pendingBusMixIds = new(StringComparer.OrdinalIgnoreCase);
    private bool _pendingChatMix;
    private long _editGeneration;
    private long _micGeneration;
    private readonly Dictionary<uint, Task<bool>> _muteRequests = [];
    [ObservableProperty] private bool _isConsoleLayout;
    [ObservableProperty] private bool _isMicConfirmed;
    [ObservableProperty] private bool _isMicPending;
    [ObservableProperty] private bool _isMatrixOpen = true;
    private bool _isPollingSessions;
    private DateTime _nextDeviceCheck;

    private DynamicChannelModel? _cachedPrimaryMic;
    private DynamicChannelModel? _cachedSystemChannel;
    private bool _disposed;
    private bool _suppressSync;
    private bool _suppressSettingsSave;
    private bool _isSyncingFromEngine;
    private int _startupInitialized;
    private DateTime _lastAutoSyncUtc = DateTime.MinValue;
    private double _autoSyncBackoffSeconds = 2.0;
    private string _updateLatestVersion = string.Empty;

    private EngineState _lastStatusEngineState = (EngineState)uint.MaxValue;
    private uint _lastStatusSampleRate;
    private uint _lastStatusBufferFrames;
    private bool _lastStatusConnected;

    public string CurrentAppVersion { get; } = ResolveAppVersion();

    public ObservableCollection<DynamicChannelModel> DynamicChannels { get; } =
    [
        new() { ChannelId = 0, Name = "System", SourceType = "app_group", Color = "#6366F1", IsSystem = true, SendA1 = true, SendB2 = true },
        new() { ChannelId = 1, Muted = true, Name = "Microphone", SourceType = "hardware_input", Color = "#F59E0B", IsSystem = false, SendA1 = false, SendB1 = true, SendB2 = true },
        new() { ChannelId = 2, Name = "Game", SourceType = "app_group", Color = "#10B981", IsSystem = false, SendA1 = true, SendB2 = true },
        new() { ChannelId = 3, Name = "Chat", SourceType = "app_group", Color = "#38BDF8", IsSystem = false, SendA1 = true, SendB2 = true },
    ];

    public ObservableCollection<DynamicChannelModel> RoutingChannels { get; } = [];
    public ObservableCollection<AudioSessionInfo> UnroutedRenderApps { get; } = [];
    public ObservableCollection<AudioSessionInfo> ActiveCaptureApps { get; } = [];

    public ObservableCollection<OutputBusModel> OutputBuses { get; } =
    [
        new() { BusId = "A1", Role = "A1", Name = "A1 Headphones" },
        new() { BusId = "A2", Role = "A2", Name = "A2 Speakers" },
        new() { BusId = "B1", Role = "B1", Name = "B1 Mic Out" },
        new() { BusId = "B2", Role = "B2", Name = "B2 Stream Mix" },
    ];

    public MicDspSettings MicDsp { get; } = new();

    public ObservableCollection<AudioDeviceInfo> InputDevices { get; } = [];
    public ObservableCollection<AudioDeviceInfo> OutputDevices { get; } = [];
    public ObservableCollection<AudioSessionInfo> AudioSessions { get; } = [];
    public ObservableCollection<RoutingRule> RoutingRules { get; } = [];
    public ObservableCollection<DiscoveredPlugin> DiscoveredPlugins { get; } = [];
    public ObservableCollection<SoundboardPadModel> SoundboardPads { get; } = CreateDefaultSoundboardPads();
    public ObservableCollection<string> Presets { get; } = ["Broadcast Warm", "Podcast Crisp", "Gaming Clean"];

    [ObservableProperty] private int _selectedNavIndex;
    [ObservableProperty] private bool _isChannelDrawerOpen;
    [ObservableProperty] private DynamicChannelModel? _selectedDrawerChannel;
    [ObservableProperty] private string _updateStatusText = string.Empty;
    [ObservableProperty] private string _updateReleaseUrl = string.Empty;
    [ObservableProperty] private string _updateInstallerUrl = string.Empty;
    [ObservableProperty] private string _updateChecksumsUrl = string.Empty;
    [ObservableProperty] private string _updateReleaseNotes = string.Empty;
    [ObservableProperty] private bool _isUpdateAvailable;
    [ObservableProperty] private bool _canDownloadUpdate;
    [ObservableProperty] private bool _isDownloadingUpdate;
    [ObservableProperty] private double _updateDownloadProgress;
    [ObservableProperty] private bool _isMicMuted;

    public event EventHandler? SpectrumUpdated;

    [ObservableProperty] private AudioSessionInfo? _selectedAudioSession;
    [ObservableProperty] private string _presetNameInput = "Broadcast Warm";

    [ObservableProperty] private bool _isDriverInstalled;
    [ObservableProperty] private string _driverStatusKey = "Driver_StatusBridge";
    [ObservableProperty] private bool _isEngineConnected;
    [ObservableProperty] private bool _isEngineProcessRunning;
    [ObservableProperty] private bool _isEngineRunning;
    [ObservableProperty] private EngineState _engineState = EngineState.Stopped;
    [ObservableProperty] private uint _sampleRate = 48000;
    [ObservableProperty] private uint _bufferFrames = 256;
    [ObservableProperty] private float _cpuLoadPercent;
    [ObservableProperty] private string _statusBadgeKey = "Status_Standby";
    [ObservableProperty] private string _engineStatusBadgeText = string.Empty;
    [ObservableProperty] private string _sampleRateDisplay = string.Empty;
    [ObservableProperty] private string _engineDiagnosticsText = string.Empty;
    [ObservableProperty] private string _lastPingMessage = string.Empty;
    [ObservableProperty] private string _lastErrorMessage = string.Empty;
    [ObservableProperty] private bool _hasLastError;
    [ObservableProperty] private string _engineActionKey = "Io_LaunchEngine";
    [ObservableProperty] private float _micGainReductionNormalized;
    [ObservableProperty] private bool _globalHotkeysEnabled = true;
    [ObservableProperty] private bool _rpcServerEnabled;
    [ObservableProperty] private string _rpcStatusKey = "Pro_RpcStopped";

    [ObservableProperty] private bool _isHealthWarning = true;
    [ObservableProperty] private string _healthMessageKey = "Health_MissingA1";
    [ObservableProperty] private string _healthWarningMessage = string.Empty;

    [ObservableProperty] private bool _hasNoOutputDevices = true;
    [ObservableProperty] private bool _hasNoInputDevices = true;
    [ObservableProperty] private bool _hasNoAudioSessions = true;
    [ObservableProperty] private bool _hasNoPlugins = true;
    [ObservableProperty] private string _activeMicDisplayName = string.Empty;

    [ObservableProperty] private bool _autoStartEngineOnLogon;
    [ObservableProperty] private bool _autoStartAppOnLogon;
    [ObservableProperty] private bool _startMinimizedToTray;
    [ObservableProperty] private bool _minimizeToTrayOnClose;
    [ObservableProperty] private bool _keepEngineRunningOnExit;

    [ObservableProperty] private bool _isStreamerMode;
    public bool ShowStreamerBusPanel => IsStreamerMode && !IsChannelDrawerOpen;
    [ObservableProperty] private bool _isMicProMode;
    [ObservableProperty] private float _micLiveLevelNormalized;
    [ObservableProperty] private string _newChannelAppProcess = string.Empty;

    [ObservableProperty] private bool _isNewChannelCreatorOpen;
    [ObservableProperty] private string _newChannelName = string.Empty;
    [ObservableProperty] private int _newChannelSourceIndex;

    [ObservableProperty] private float _chatMixBalance;
    [ObservableProperty] private string _chatMixDisplayText = "50 / 50";
    [ObservableProperty] private bool _hasNoUnroutedRenderApps = true;
    [ObservableProperty] private bool _hasNoActiveCaptureApps = true;
    [ObservableProperty] private bool _canQuickAddMedia = true;
    [ObservableProperty] private bool _canQuickAddAux = true;

    public OutputBusModel? PrimaryOutputBus => OutputBuses.Count > 0 ? OutputBuses[0] : null;
    public DynamicChannelModel? SystemChannel => _cachedSystemChannel ??= DynamicChannels.FirstOrDefault(c => c.IsSystem || c.ChannelId == 0);
    public DynamicChannelModel? PrimaryMicChannel => _cachedPrimaryMic ??= DynamicChannels.FirstOrDefault(c => c.IsHardwareInput);

    public event EventHandler<bool>? GlobalHotkeysEnabledChanged;

    public MainViewModel()
    {
        _rpcServer = new LocalAutomationServer(HandleRpcAsync, port: 18923);
        _appSettings = _settingsService.Load();

        _suppressSettingsSave = true;
        try
        {
            if (!string.IsNullOrWhiteSpace(_appSettings.Language) &&
                !string.Equals(_appSettings.Language, LocalizationService.Instance.CurrentLanguage, StringComparison.OrdinalIgnoreCase))
            {
                LocalizationService.Instance.SetLanguage(_appSettings.Language);
            }

            IsStreamerMode = _appSettings.IsStreamerMode;
            GlobalHotkeysEnabled = _appSettings.GlobalHotkeysEnabled;
            StartMinimizedToTray = _appSettings.StartMinimizedToTray;
            MinimizeToTrayOnClose = _appSettings.MinimizeToTrayOnClose;
            KeepEngineRunningOnExit = _appSettings.KeepEngineRunningOnExit;
            AutoStartEngineOnLogon = _startupService.IsEngineAutoStartEnabled();
            AutoStartAppOnLogon = _startupService.IsAppAutoStartEnabled();
            if (_appSettings.RpcServerEnabled)
            {
                RpcServerEnabled = true;
            }
        }
        finally
        {
            _suppressSettingsSave = false;
        }

        LocalizationService.Instance.PropertyChanged += OnLocalizationPropertyChanged;

        AttachChannelHandlers();
        AttachBusHandlers();
        RebuildConsoleChannelCollections();
        MicDsp.PropertyChanged += OnMicDspPropertyChanged;

        _micDspDebounceTimer = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(45) };
        _micDspDebounceTimer.Tick += OnMicDspDebounceTick;

        _mixDebounceTimer = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(35) };
        _mixDebounceTimer.Tick += OnMixDebounceTick;

        _sessionPollTimer = new DispatcherTimer(DispatcherPriority.Background)
        {
            Interval = TimeSpan.FromMilliseconds(2500),
        };
        _sessionPollTimer.Tick += OnSessionPollTick;
        _sessionPollTimer.Start();

        RefreshLocalizedStatusStrings();
        UpdateHealthCheck();
        UpdateDeviceEmptyStates();

        _telemetryTimer = new DispatcherTimer(DispatcherPriority.Render)
        {
            Interval = TimeSpan.FromMilliseconds(16.6)
        };
        _telemetryTimer.Tick += OnTelemetryTick;
        _telemetryTimer.Start();
    }

    private void OnLocalizationPropertyChanged(object? sender, PropertyChangedEventArgs e)
    {
        if (e.PropertyName == nameof(LocalizationService.Revision))
        {
            if (!_suppressSettingsSave)
            {
                _appSettings.Language = LocalizationService.Instance.CurrentLanguage;
                _settingsService.Save(_appSettings);
            }

            RefreshLocalizedStatusStrings(force: true);
            UpdateHealthCheck();
            UpdateActiveMicDisplayName();
        }
    }

    private async void OnMicDspDebounceTick(object? sender, EventArgs e)
    {
        _micDspDebounceTimer.Stop();
        if (_disposed)
        {
            return;
        }

        try
        {
            CheckResponse(await _pipeClient.SetMicDspAsync(MicDsp));
        }
        catch (Exception ex)
        {
            SetError(ex.Message);
        }
    }

    private async void OnMixDebounceTick(object? sender, EventArgs e)
    {
        _mixDebounceTimer.Stop();
        if (_disposed)
        {
            return;
        }

        uint[] mixIds = [.. _pendingChannelMixIds];
        uint[] fullDspIds = [.. _pendingChannelFullDspIds];
        string[] busIds = [.. _pendingBusMixIds];
        bool sendChatMix = _pendingChatMix;
        _pendingChannelMixIds.Clear();
        _pendingChannelFullDspIds.Clear();
        _pendingBusMixIds.Clear();
        _pendingChatMix = false;

        try
        {
            if (sendChatMix)
            {
                CheckResponse(await _pipeClient.SetChatMixAsync(ChatMixBalance));
            }

            foreach (uint cid in mixIds)
            {
                DynamicChannelModel? ch = DynamicChannels.FirstOrDefault(c => c.ChannelId == cid);
                if (ch is not null)
                {
                    CheckResponse(await _pipeClient.SetChannelDspAsync(ch.ChannelId, ch.Volume, ch.Muted, ch.Solo, ch.Pan));
                }
            }

            foreach (uint cid in fullDspIds)
            {
                DynamicChannelModel? ch = DynamicChannels.FirstOrDefault(c => c.ChannelId == cid);
                if (ch is not null)
                {
                    CheckResponse(await _pipeClient.SetChannelFullDspAsync(ch));
                }
            }

            foreach (string busId in busIds)
            {
                OutputBusModel? bus = OutputBuses.FirstOrDefault(b => string.Equals(b.BusId, busId, StringComparison.OrdinalIgnoreCase));
                if (bus is not null)
                {
                    CheckResponse(await _pipeClient.SetOutputBusMixAsync(bus.BusId, bus.Volume, bus.Muted));
                }
            }
        }
        catch (Exception ex)
        {
            SetError(ex.Message);
        }
    }

    private void AttachChannelHandlers()
    {
        foreach (DynamicChannelModel ch in DynamicChannels)
        {
            ch.PropertyChanged -= OnDynamicChannelPropertyChanged;
            ch.PropertyChanged += OnDynamicChannelPropertyChanged;
        }
        _cachedSystemChannel = DynamicChannels.FirstOrDefault(c => c.IsSystem || c.ChannelId == 0);
        _cachedPrimaryMic = DynamicChannels.FirstOrDefault(c => c.IsHardwareInput);
    }

    private void RebuildConsoleChannelCollections()
    {
        _cachedSystemChannel = DynamicChannels.FirstOrDefault(c => c.IsSystem || c.ChannelId == 0);
        _cachedPrimaryMic = DynamicChannels.FirstOrDefault(c => c.IsHardwareInput);

        List<DynamicChannelModel> desired = DynamicChannels
            .Where(c => !c.IsSystem && c.ChannelId != 0 && !c.IsHardwareInput)
            .ToList();

        for (int i = RoutingChannels.Count - 1; i >= 0; i--)
        {
            if (!desired.Contains(RoutingChannels[i]))
            {
                RoutingChannels.RemoveAt(i);
            }
        }

        for (int i = 0; i < desired.Count; i++)
        {
            int idx = RoutingChannels.IndexOf(desired[i]);
            if (idx < 0)
            {
                RoutingChannels.Insert(Math.Min(i, RoutingChannels.Count), desired[i]);
            }
            else if (idx != i)
            {
                RoutingChannels.Move(idx, i);
            }
        }

        CanQuickAddMedia = !RoutingChannels.Any(c => string.Equals(c.IconKind, "Media", StringComparison.OrdinalIgnoreCase));
        CanQuickAddAux = !RoutingChannels.Any(c => string.Equals(c.IconKind, "Aux", StringComparison.OrdinalIgnoreCase));
        OnPropertyChanged(nameof(SystemChannel));
        OnPropertyChanged(nameof(PrimaryMicChannel));
        RebuildAppRoutingTrays();
    }

    private void RebuildAppRoutingTrays()
    {
        var boundApps = new HashSet<string>(StringComparer.OrdinalIgnoreCase);

        foreach (var session in AudioSessions)
        {
            session.LoopbackCapture = !session.IsCapture && RoutingChannels.Any(c => c.EchoLockedA1A2 &&
                c.BoundApps.Contains(session.AppName, StringComparer.OrdinalIgnoreCase));
            var devices = session.IsCapture ? InputDevices : OutputDevices;
            session.CurrentDeviceName = devices.FirstOrDefault(d => d.Id == session.DeviceId)?.Name
                ?? LocalizationService.Instance.GetString("Mix_NoSource");
        }
        foreach (DynamicChannelModel ch in RoutingChannels)
        {
            for (int i = ch.BoundAppChips.Count - 1; i >= 0; i--)
            {
                string existingProc = ch.BoundAppChips[i].ProcessName;
                if (!ch.BoundApps.Any(a => string.Equals(a, existingProc, StringComparison.OrdinalIgnoreCase)))
                {
                    ch.BoundAppChips.RemoveAt(i);
                }
            }

            foreach (string proc in ch.BoundApps)
            {
                if (string.IsNullOrWhiteSpace(proc))
                {
                    continue;
                }

                boundApps.Add(proc);
                RoutedAppChip? chip = ch.BoundAppChips.FirstOrDefault(
                    x => string.Equals(x.ProcessName, proc, StringComparison.OrdinalIgnoreCase));
                bool isLive = ch.SourceReady && AudioSessions.Any(s => !s.IsCapture && s.IsActive &&
                    string.Equals(s.AppName, proc, StringComparison.OrdinalIgnoreCase) &&
                    (ch.EchoLockedA1A2 || string.Equals(s.DeviceId, ch.DeviceId, StringComparison.OrdinalIgnoreCase)));
                if (chip is null)
                {
                    ch.BoundAppChips.Add(new RoutedAppChip
                    {
                        ChannelId = ch.ChannelId,
                        ProcessName = proc,
                        IsLiveActive = isLive,
                    });
                }
                else
                {
                    chip.IsLiveActive = isLive;
                }
            }

            ch.NotifyBoundAppsChanged();
        }

        List<AudioSessionInfo> nextUnrouted = AudioSessions
            .Where(s => !s.IsCapture && !string.IsNullOrWhiteSpace(s.AppName) && !boundApps.Contains(s.AppName))
            .ToList();
        ReconcileSessionCollection(UnroutedRenderApps, nextUnrouted);
        HasNoUnroutedRenderApps = UnroutedRenderApps.Count == 0;

        List<AudioSessionInfo> nextCapture = AudioSessions
            .Where(s => s.IsCapture && !string.IsNullOrWhiteSpace(s.AppName))
            .ToList();
        ReconcileSessionCollection(ActiveCaptureApps, nextCapture);
        HasNoActiveCaptureApps = ActiveCaptureApps.Count == 0;
    }

    private static void ReconcileSessionCollection(
        ObservableCollection<AudioSessionInfo> target,
        IReadOnlyList<AudioSessionInfo> incoming)
    {
        var incomingByApp = new Dictionary<string, AudioSessionInfo>(StringComparer.OrdinalIgnoreCase);
        foreach (AudioSessionInfo s in incoming)
        {
            incomingByApp[$"{s.IsCapture}:{s.AppName}"] = s;
        }

        for (int i = target.Count - 1; i >= 0; i--)
        {
            if (!incomingByApp.ContainsKey($"{target[i].IsCapture}:{target[i].AppName}"))
            {
                target.RemoveAt(i);
            }
        }

        for (int i = 0; i < incoming.Count; i++)
        {
            AudioSessionInfo src = incoming[i];
            int existingIdx = -1;
            for (int j = 0; j < target.Count; j++)
            {
                if (target[j].IsCapture == src.IsCapture && string.Equals(target[j].AppName, src.AppName, StringComparison.OrdinalIgnoreCase))
                {
                    existingIdx = j;
                    break;
                }
            }

            if (existingIdx >= 0)
            {
                AudioSessionInfo existing = target[existingIdx];
                existing.Pid = src.Pid;
                existing.Peak = src.Peak;
                existing.Volume = src.Volume;
                existing.IsMuted = src.IsMuted;
                existing.IsActive = src.IsActive;
                existing.DeviceId = src.DeviceId;
                if (existingIdx != i)
                {
                    target.Move(existingIdx, i);
                }
            }
            else
            {
                target.Insert(i, src);
            }
        }
    }

    partial void OnChatMixBalanceChanged(float value)
    {
        float clamped = Math.Clamp(value, -1.0f, 1.0f);
        if (MathF.Abs(clamped) < 0.03f)
        {
            ChatMixDisplayText = "50 / 50";
        }
        else if (clamped < 0)
        {
            int pct = (int)MathF.Round(MathF.Abs(clamped) * 100f);
            ChatMixDisplayText = $"Game +{pct}%";
        }
        else
        {
            int pct = (int)MathF.Round(clamped * 100f);
            ChatMixDisplayText = $"Chat +{pct}%";
        }

        if (!_suppressSync)
        {
            _pendingChatMix = true;
            RestartMixDebounce();
        }
    }

    [RelayCommand]
    private void ResetChatMix() => ChatMixBalance = 0.0f;

    private async void OnSessionPollTick(object? sender, EventArgs e)
    {
        if (_disposed || !IsEngineConnected || _isSyncingFromEngine || _isPollingSessions)
        {
            return;
        }

        _isPollingSessions = true;
        try
        {
            PipeResult<IReadOnlyList<AudioSessionInfo>> res = await _pipeClient.ListSessionsResultAsync();
            if (res.Ok && !_disposed)
            {
                ReconcileSessionCollection(AudioSessions, res.Data);
                HasNoAudioSessions = AudioSessions.Count == 0;
                RebuildAppRoutingTrays();
                if (DateTime.UtcNow >= _nextDeviceCheck && !_mixDebounceTimer.IsEnabled && !IsMicPending)
                {
                    _nextDeviceCheck = DateTime.UtcNow.AddSeconds(4);
                    await RefreshConnectionStateAsync();
                }
            }
        }
        catch
        {
            // Non-fatal background poll
        }
        finally
        {
            _isPollingSessions = false;
        }
    }

    private async Task RefreshConnectionStateAsync()
    {
        // Update only connectivity here. A poll must never overwrite an edit in progress.
        long stamp = _editGeneration;
        var channels = await _pipeClient.ListChannelsAsync();
        var buses = await _pipeClient.ListOutputBusesAsync();
        if (_disposed || _isSyncingFromEngine || stamp != _editGeneration || channels.Count == 0 || buses.Count == 0) return;
        bool changed = false;
        foreach (var source in channels)
        {
            var local = DynamicChannels.FirstOrDefault(c => c.ChannelId == source.ChannelId);
            if (local is null) continue;
            changed |= local.SourceReady != source.SourceReady || local.DeviceId != source.DeviceId;
            local.SourceReady = source.SourceReady;
        }
        foreach (var bus in buses)
        {
            var local = OutputBuses.FirstOrDefault(b => b.BusId == bus.BusId);
            if (local is null) continue;
            changed |= local.Active != bus.Active || local.DeviceId != bus.DeviceId;
            local.Active = bus.Active;
        }
        if (changed)
        {
            await RefreshDevicesAsync();
            if (stamp == _editGeneration) await RefreshV2MixerStateAsync();
        }
        UpdateHealthCheck();
    }

    private void AttachBusHandlers()
    {
        foreach (OutputBusModel bus in OutputBuses)
        {
            bus.PropertyChanged -= OnOutputBusPropertyChanged;
            bus.PropertyChanged += OnOutputBusPropertyChanged;
        }
    }

    partial void OnGlobalHotkeysEnabledChanged(bool value)
    {
        GlobalHotkeysEnabledChanged?.Invoke(this, value);
        if (!_suppressSettingsSave)
        {
            _appSettings.GlobalHotkeysEnabled = value;
            _settingsService.Save(_appSettings);
        }
    }

    partial void OnIsStreamerModeChanged(bool value)
    {
        OnPropertyChanged(nameof(ShowStreamerBusPanel));
        if (!_suppressSettingsSave)
        {
            _appSettings.IsStreamerMode = value;
            _settingsService.Save(_appSettings);
        }
    }

    partial void OnIsChannelDrawerOpenChanged(bool value)
        => OnPropertyChanged(nameof(ShowStreamerBusPanel));

    partial void OnAutoStartEngineOnLogonChanged(bool value)
    {
        if (_suppressSettingsSave)
        {
            return;
        }

        try
        {
            string? engineExe = _processManager.FindEngineExecutable();
            _startupService.SetEngineAutoStart(value, engineExe);
            _appSettings.AutoStartEngineOnLogon = value;
            _settingsService.Save(_appSettings);
            ClearError();
        }
        catch (Exception ex)
        {
            SetError(ex.Message);
            _suppressSettingsSave = true;
            try
            {
                AutoStartEngineOnLogon = !value;
            }
            finally
            {
                _suppressSettingsSave = false;
            }
        }
    }

    partial void OnAutoStartAppOnLogonChanged(bool value)
    {
        if (_suppressSettingsSave)
        {
            return;
        }

        try
        {
            string? uiExe = Environment.ProcessPath;
            _startupService.SetAppAutoStart(value, uiExe, StartMinimizedToTray);
            _appSettings.AutoStartAppOnLogon = value;
            _settingsService.Save(_appSettings);
            ClearError();
        }
        catch (Exception ex)
        {
            SetError(ex.Message);
            _suppressSettingsSave = true;
            try
            {
                AutoStartAppOnLogon = !value;
            }
            finally
            {
                _suppressSettingsSave = false;
            }
        }
    }

    partial void OnStartMinimizedToTrayChanged(bool value)
    {
        if (_suppressSettingsSave)
        {
            return;
        }

        try
        {
            _appSettings.StartMinimizedToTray = value;
            _settingsService.Save(_appSettings);
            if (AutoStartAppOnLogon)
            {
                _startupService.SetAppAutoStart(true, Environment.ProcessPath, value);
            }
        }
        catch (Exception ex)
        {
            SetError(ex.Message);
        }
    }

    partial void OnMinimizeToTrayOnCloseChanged(bool value)
    {
        if (!_suppressSettingsSave)
        {
            _appSettings.MinimizeToTrayOnClose = value;
            _settingsService.Save(_appSettings);
        }
    }

    partial void OnKeepEngineRunningOnExitChanged(bool value)
    {
        if (!_suppressSettingsSave)
        {
            _appSettings.KeepEngineRunningOnExit = value;
            _settingsService.Save(_appSettings);
        }
    }

    partial void OnLastErrorMessageChanged(string value)
        => HasLastError = !string.IsNullOrWhiteSpace(value);

    partial void OnRpcServerEnabledChanged(bool value)
    {
        if (value)
        {
            _rpcServer.Start();
            RpcStatusKey = "Pro_RpcRunning";
        }
        else
        {
            _ = _rpcServer.StopAsync();
            RpcStatusKey = "Pro_RpcStopped";
        }

        if (!_suppressSettingsSave)
        {
            _appSettings.RpcServerEnabled = value;
            _settingsService.Save(_appSettings);
        }
    }

    private void OnDynamicChannelPropertyChanged(object? sender, PropertyChangedEventArgs e)
    {
        if (_suppressSync || sender is not DynamicChannelModel ch)
        {
            return;
        }

        switch (e.PropertyName)
        {
            case nameof(DynamicChannelModel.Muted):
                _editGeneration++;
                _pendingChannelMixIds.Remove(ch.ChannelId);
                _muteRequests[ch.ChannelId] = CommitMuteAsync(ch, ch.Muted);
                break;
            case nameof(DynamicChannelModel.Volume):
            case nameof(DynamicChannelModel.Solo):
            case nameof(DynamicChannelModel.Pan):
                _pendingChannelMixIds.Add(ch.ChannelId);
                RestartMixDebounce();
                break;
            case nameof(DynamicChannelModel.SendA1):
                _ = SafeFireAsync(() => _pipeClient.SetChannelSendAsync(ch.ChannelId, "A1", ch.SendA1));
                break;
            case nameof(DynamicChannelModel.SendA2):
                _ = SafeFireAsync(() => _pipeClient.SetChannelSendAsync(ch.ChannelId, "A2", ch.SendA2));
                break;
            case nameof(DynamicChannelModel.SendB1):
                _ = SafeFireAsync(() => _pipeClient.SetChannelSendAsync(ch.ChannelId, "B1", ch.SendB1));
                break;
            case nameof(DynamicChannelModel.SendB2):
                _ = SafeFireAsync(() => _pipeClient.SetChannelSendAsync(ch.ChannelId, "B2", ch.SendB2));
                break;
            case nameof(DynamicChannelModel.DeviceId):
                if (ch.DeviceId is null) return;
                _ = SafeFireAsync(() => _pipeClient.BindChannelSourceAsync(ch.ChannelId, ch.SourceType, ch.DeviceId), refresh: true);
                UpdateHealthCheck();
                UpdateActiveMicDisplayName();
                break;
            case nameof(DynamicChannelModel.EqLowDb):
            case nameof(DynamicChannelModel.EqMidDb):
            case nameof(DynamicChannelModel.EqHighDb):
            case nameof(DynamicChannelModel.CompEnabled):
            case nameof(DynamicChannelModel.CompThresholdDb):
            case nameof(DynamicChannelModel.DuckSourceId):
            case nameof(DynamicChannelModel.DuckDepthDb):
                _pendingChannelFullDspIds.Add(ch.ChannelId);
                RestartMixDebounce();
                break;
        }
    }

    private void OnOutputBusPropertyChanged(object? sender, PropertyChangedEventArgs e)
    {
        if (_suppressSync || sender is not OutputBusModel bus)
        {
            return;
        }

        if (e.PropertyName is nameof(OutputBusModel.DeviceId))
        {
            if (bus.DeviceId is null) return;
            _ = SafeFireAsync(() => _pipeClient.BindOutputBusAsync(bus.BusId, bus.DeviceId, bus.Volume, bus.Muted), refresh: true);
            UpdateHealthCheck();
        }
        else if (e.PropertyName == nameof(OutputBusModel.Muted))
        {
            _pendingBusMixIds.Remove(bus.BusId);
            _ = SafeFireAsync(() => _pipeClient.SetOutputBusMixAsync(bus.BusId, bus.Volume, bus.Muted));
        }
        else if (e.PropertyName == nameof(OutputBusModel.Volume))
        {
            _pendingBusMixIds.Add(bus.BusId);
            RestartMixDebounce();
        }
    }

    private void RestartMixDebounce()
    {
        _editGeneration++;
        _mixDebounceTimer.Stop();
        _mixDebounceTimer.Start();
    }

    private bool CheckResponse(EnginePipeResponse response)
    {
        if (!response.Ok) SetError(response.Error ?? LocalizationService.Instance.GetString("Mix_RequestFailed"));
        return response.Ok;
    }

    private async Task<bool> CommitMuteAsync(DynamicChannelModel channel, bool muted)
    {
        bool mic = channel.ChannelId == 1;
        if (mic)
        {
            IsMicPending = true;
            IsMicConfirmed = false;
        }
        try
        {
            bool ok = CheckResponse(await _pipeClient.SetChannelDspAsync(channel.ChannelId,
                channel.Volume, muted, channel.Solo, channel.Pan));
            if (channel.Muted != muted) return false;
            if (ok)
            {
                if (mic)
                {
                    IsMicMuted = muted;
                    IsMicConfirmed = true;
                }
                return true;
            }
        }
        catch (Exception ex) { SetError(ex.Message); }
        finally
        {
            if (mic && channel.Muted == muted) IsMicPending = false;
        }
        await RefreshV2MixerStateAsync();
        return false;
    }

    private async Task<bool> RequestMuteAsync(uint id, bool? value)
    {
        var channel = DynamicChannels.FirstOrDefault(c => c.ChannelId == id);
        if (channel is null || !IsEngineConnected) return false;
        bool target = value ?? !channel.Muted;
        if (target == channel.Muted) return await CommitMuteAsync(channel, target);
        channel.Muted = target;
        return _muteRequests.TryGetValue(id, out var pending) && await pending;
    }

    private async Task SafeFireAsync(Func<Task<EnginePipeResponse>> action, bool refresh = false)
    {
        _editGeneration++;
        try
        {
            if (!CheckResponse(await action()) || refresh) await RefreshV2MixerStateAsync();
        }
        catch (Exception ex) { SetError(ex.Message); }
    }

    private async Task SyncMicAsync()
    {
        long revision = _micGeneration;
        var snapshot = await _pipeClient.GetMicDspAsync();
        if (_disposed || revision != _micGeneration) return;
        _micDspDebounceTimer.Stop();
        _suppressSync = true;
        try { MicDsp.ApplySnapshot(snapshot); }
        finally { _suppressSync = false; }
    }

    private async Task<bool> LoadAndSyncPresetAsync(string name)
    {
        _micDspDebounceTimer.Stop();
        _micGeneration++;
        try
        {
            if (!CheckResponse(await _pipeClient.LoadPresetAsync(name))) return false;
            await SyncMicAsync();
            return true;
        }
        catch (Exception ex) { SetError(ex.Message); return false; }
    }

    private void OnMicDspPropertyChanged(object? sender, PropertyChangedEventArgs e)
    {
        if (_suppressSync) return;
        _micGeneration++;
        _micDspDebounceTimer.Stop();
        _micDspDebounceTimer.Start();
    }

    public void SetTelemetryActive(bool active)
    {
        if (_disposed)
        {
            return;
        }

        if (active && !_telemetryTimer.IsEnabled)
        {
            OnTelemetryTick(this, EventArgs.Empty);
            _telemetryTimer.Start();
            if (!_sessionPollTimer.IsEnabled)
            {
                _sessionPollTimer.Start();
            }
        }
        else if (!active && _telemetryTimer.IsEnabled)
        {
            _telemetryTimer.Stop();
            _sessionPollTimer.Stop();
        }
    }

    private void OnTelemetryTick(object? sender, EventArgs e)
    {
        if (_telemetryReader.TryRead(out TelemetryHeader header, _channelBuffer, _busBuffer, SpectrumDb))
        {
            SpectrumUpdated?.Invoke(this, EventArgs.Empty);
            EngineState state = Enum.IsDefined(typeof(EngineState), header.EngineState)
                ? (EngineState)header.EngineState
                : EngineState.Stopped;

            bool wasConnected = IsEngineConnected;
            bool nowConnected = state != EngineState.Stopped;
            IsEngineConnected = nowConnected;
            if (wasConnected != nowConnected)
            {
                SetEngineProcessState(nowConnected);
                if (!nowConnected) IsMicConfirmed = false;
                UpdateHealthCheck();
            }

            EngineState = state;
            SampleRate = header.SampleRate > 0 ? header.SampleRate : 48000;
            BufferFrames = header.BufferFrames;
            CpuLoadPercent = header.CpuLoadPercent;

            if (nowConnected &&
                (!wasConnected ||
                 ((OutputDevices.Count == 0 || InputDevices.Count == 0) &&
                  (DateTime.UtcNow - _lastAutoSyncUtc).TotalSeconds >= _autoSyncBackoffSeconds)) &&
                !_isSyncingFromEngine)
            {
                _ = SyncAllFromEngineAsync();
            }

            foreach (DynamicChannelModel ch in DynamicChannels)
            {
                if (ch.ChannelId >= TelemetryConstants.MaxChannels)
                {
                    continue;
                }

                ChannelMeterFrame frame = _channelBuffer[ch.ChannelId];
                ch.PeakLeft = frame.PeakLeft;
                ch.PeakRight = frame.PeakRight;
                ch.RmsLeft = frame.RmsLeft;
                ch.RmsRight = frame.RmsRight;
                ch.GainReductionDb = frame.GainReductionDb;
                ch.IsClipping = frame.IsClipping;
                ch.IsActive = frame.IsActive;
            }

            int busCount = (int)Math.Min(header.BusCount, TelemetryConstants.MaxBuses);
            for (int i = 0; i < busCount && i < OutputBuses.Count; i++)
            {
                ChannelMeterFrame frame = _busBuffer[i];
                OutputBusModel bus = OutputBuses[i];
                bus.PeakLeft = frame.PeakLeft;
                bus.PeakRight = frame.PeakRight;
                bus.RmsLeft = frame.RmsLeft;
                bus.RmsRight = frame.RmsRight;
                bus.IsClipping = frame.IsClipping;
            }

            DynamicChannelModel? mic = _cachedPrimaryMic;
            MicGainReductionNormalized = mic is not null
                ? Math.Clamp(MathF.Abs(mic.GainReductionDb) / 24.0f, 0.0f, 1.0f)
                : 0f;
            MicLiveLevelNormalized = mic is not null
                ? Math.Clamp(MathF.Max(mic.PeakLeft, mic.PeakRight), 0.0f, 1.0f)
                : 0f;
        }
        else if (IsEngineConnected)
        {
            IsEngineConnected = false;
            IsMicConfirmed = false;
            UpdateHealthCheck();
            SetEngineProcessState(false);
            _autoSyncBackoffSeconds = 2.0;
            EngineState = EngineState.Stopped;
            CpuLoadPercent = 0f;
            MicGainReductionNormalized = 0f;
            MicLiveLevelNormalized = 0f;

            foreach (DynamicChannelModel ch in DynamicChannels)
            {
                ch.PeakLeft = 0f;
                ch.PeakRight = 0f;
                ch.RmsLeft = 0f;
                ch.RmsRight = 0f;
                ch.GainReductionDb = 0f;
                ch.IsClipping = false;
                ch.IsActive = false;
            }

            foreach (OutputBusModel bus in OutputBuses)
            {
                bus.PeakLeft = 0f;
                bus.PeakRight = 0f;
                bus.RmsLeft = 0f;
                bus.RmsRight = 0f;
                bus.IsClipping = false;
            }
        }

        RefreshLocalizedStatusStrings();
    }

    private void SetEngineProcessState(bool running)
    {
        IsEngineProcessRunning = running;
        IsEngineRunning = running;
        EngineActionKey = running ? "Io_StopEngine" : "Io_LaunchEngine";
    }

    private void SetError(string? message)
        => LastErrorMessage = message ?? string.Empty;

    private void ClearError()
        => LastErrorMessage = string.Empty;

    private void UpdateDeviceEmptyStates()
    {
        HasNoOutputDevices = OutputDevices.Count == 0;
        HasNoInputDevices = InputDevices.Count == 0;
        HasNoAudioSessions = AudioSessions.Count == 0;
        HasNoPlugins = DiscoveredPlugins.Count == 0;
        UpdateActiveMicDisplayName();
    }

    private void UpdateActiveMicDisplayName()
    {
        string? devId = PrimaryMicChannel?.DeviceId;
        if (!string.IsNullOrWhiteSpace(devId))
        {
            AudioDeviceInfo? match = InputDevices.FirstOrDefault(d => string.Equals(d.Id, devId, StringComparison.OrdinalIgnoreCase));
            if (match is not null)
            {
                ActiveMicDisplayName = match.Name;
                return;
            }
        }

        ActiveMicDisplayName = InputDevices.FirstOrDefault(d => d.IsDefault)?.Name
                               ?? LocalizationService.Instance.GetString("Status_Standby");
    }

    private void UpdateHealthCheck()
    {
        bool a1Ready = IsEngineConnected && PrimaryOutputBus is { Active: true, DeviceId.Length: > 0 };
        bool micReady = PrimaryMicChannel is { SourceReady: true, DeviceId.Length: > 0 } mic && InputDevices.Any(d => d.Id == mic.DeviceId);
        bool ready = a1Ready && micReady;
        IsHealthWarning = !ready;
        HealthMessageKey = ready ? "Health_AllReady" : "Health_MissingA1";
        HealthWarningMessage = LocalizationService.Instance.GetString(HealthMessageKey);
    }

    private void RefreshLocalizedStatusStrings(bool force = false)
    {
        if (!force &&
            _lastStatusEngineState == EngineState &&
            _lastStatusSampleRate == SampleRate &&
            _lastStatusBufferFrames == BufferFrames &&
            _lastStatusConnected == IsEngineConnected)
        {
            return;
        }

        _lastStatusEngineState = EngineState;
        _lastStatusSampleRate = SampleRate;
        _lastStatusBufferFrames = BufferFrames;
        _lastStatusConnected = IsEngineConnected;

        LocalizationService loc = LocalizationService.Instance;

        StatusBadgeKey = EngineState switch
        {
            EngineState.Running => "Status_Connected",
            EngineState.Degraded => "Status_Degraded",
            _ => "Status_Standby",
        };
        EngineStatusBadgeText = loc.GetString(StatusBadgeKey);

        SampleRateDisplay = IsEngineConnected
            ? string.Format(loc.GetString("Status_SampleRateFormat"), SampleRate, BufferFrames)
            : loc.GetString("Status_SampleRateOffline");
        EngineDiagnosticsText = SampleRateDisplay;
    }

    [RelayCommand]
    private void ToggleLanguage() => LocalizationService.Instance.ToggleLanguage();

    [RelayCommand]
    private void ToggleMicMute()
    {
        DynamicChannelModel? mic = PrimaryMicChannel;
        if (mic is not null)
        {
            mic.Muted = !mic.Muted;
        }
    }

    public void ToggleDirectMonitor() => MicDsp.DirectMonitor = !MicDsp.DirectMonitor;

    [RelayCommand]
    private void ToggleNewChannelCreator() => IsNewChannelCreatorOpen = !IsNewChannelCreatorOpen;

    [RelayCommand]
    private Task AssignSelectedAppAsync(DynamicChannelModel? channel)
    {
        if (channel is null || SelectedAudioSession is not { IsCapture: false } session)
        {
            SetError(LocalizationService.Instance.GetString("Mix_SelectApp"));
            return Task.CompletedTask;
        }
        return DropProcessOnChannelAsync(session.AppName, channel);
    }

    [RelayCommand]
    private async Task CreateNewChannelAsync()
    {
        string name = string.IsNullOrWhiteSpace(NewChannelName)
            ? LocalizationService.Instance.GetString("Ch_DefaultName")
            : NewChannelName.Trim();
        if (name == "Ch_DefaultName")
        {
            name = "Custom";
        }

        string sourceType = NewChannelSourceIndex switch
        {
            1 => "hardware_input",
            2 => "process_loopback",
            _ => "app_group",
        };

        string[] palette = ["#A855F7", "#10B981", "#F59E0B", "#EC4899", "#38BDF8"];
        string color = palette[DynamicChannels.Count % palette.Length];

        (bool ok, uint createdId) = await _pipeClient.CreateChannelAsync(name, sourceType, color);
        if (ok)
        {
            if (sourceType != "hardware_input" && !string.IsNullOrWhiteSpace(NewChannelAppProcess))
            {
                CheckResponse(await _pipeClient.BindAppToChannelAsync(NewChannelAppProcess.Trim(), createdId));
            }
            await RefreshV2MixerStateAsync();
        }
        else
        {
            SetError(LocalizationService.Instance.GetString("Mix_CreateFailed"));
            return;
        }

        NewChannelName = string.Empty;
        NewChannelAppProcess = string.Empty;
        IsNewChannelCreatorOpen = false;
    }

    [RelayCommand]
    private Task QuickAddMediaChannelAsync() => QuickCreatePresetChannelAsync("Media", "#A855F7");

    [RelayCommand]
    private Task QuickAddAuxChannelAsync() => QuickCreatePresetChannelAsync("Aux", "#EC4899");

    private async Task QuickCreatePresetChannelAsync(string name, string color)
    {
        if (DynamicChannels.Any(c => string.Equals(c.Name, name, StringComparison.OrdinalIgnoreCase)))
        {
            return;
        }

        (bool ok, uint _) = await _pipeClient.CreateChannelAsync(name, "app_group", color);
        if (ok)
        {
            await RefreshV2MixerStateAsync();
        }
        else
        {
            SetError(LocalizationService.Instance.GetString("Mix_CreateFailed"));
        }
    }

    [RelayCommand]
    private async Task DeleteChannelAsync(DynamicChannelModel? channel)
    {
        if (channel is null || !channel.CanDelete)
        {
            return;
        }

        if (!CheckResponse(await _pipeClient.DeleteChannelAsync(channel.ChannelId))) return;
        DynamicChannels.Remove(channel);
        _cachedPrimaryMic = DynamicChannels.FirstOrDefault(c => c.IsHardwareInput);
        RebuildConsoleChannelCollections();
    }

    [RelayCommand]
    private async Task RemoveBoundAppChipAsync(RoutedAppChip? chip)
    {
        if (chip is null || string.IsNullOrWhiteSpace(chip.ProcessName))
        {
            return;
        }

        DynamicChannelModel? owner = DynamicChannels.FirstOrDefault(c => c.ChannelId == chip.ChannelId);
        if (!CheckResponse(await _pipeClient.UnbindAppFromChannelAsync(chip.ProcessName, chip.ChannelId))) return;
        if (owner is not null)
        {
            string? existing = owner.BoundApps.FirstOrDefault(
                a => string.Equals(a, chip.ProcessName, StringComparison.OrdinalIgnoreCase));
            if (existing is not null)
            {
                owner.BoundApps.Remove(existing);
            }
        }
        RebuildAppRoutingTrays();
    }

    [RelayCommand]
    private async Task UnbindAppFromChannelAsync(object? parameter)
    {
        if (parameter is ValueTuple<DynamicChannelModel, string> pair)
        {
            if (!CheckResponse(await _pipeClient.UnbindAppFromChannelAsync(pair.Item2, pair.Item1.ChannelId))) return;
            pair.Item1.BoundApps.Remove(pair.Item2);
        }
    }

    [RelayCommand]
    private async Task AutoSetupDefaultsAsync()
    {
        EnginePipeResponse resp = await _pipeClient.AutoSetupDefaultsAsync();
        if (resp.Ok)
        {
            ClearError();
            await RefreshV2MixerStateAsync();
        }
        else
        {
            CheckResponse(resp);
        }
    }

    [RelayCommand]
    private async Task ImportAutoEqAsync()
    {
        var dialog = new OpenFileDialog
        {
            Filter = "AutoEq Parametric EQ (*.txt)|*.txt|All Files (*.*)|*.*",
        };

        if (dialog.ShowDialog() == true && File.Exists(dialog.FileName))
        {
            string content = await File.ReadAllTextAsync(dialog.FileName);
            AutoEqProfile profile = AutoEqParser.Parse(content);
            AutoEqParser.ApplyTo(profile, MicDsp);
        }
    }

    [RelayCommand]
    private async Task ScanPluginsAsync()
    {
        IReadOnlyList<DiscoveredPlugin> plugins = await Task.Run(PluginScanner.ScanStandardDirectories);
        DiscoveredPlugins.Clear();
        foreach (DiscoveredPlugin plugin in plugins)
        {
            DiscoveredPlugins.Add(plugin);
        }
        HasNoPlugins = DiscoveredPlugins.Count == 0;
    }

    [RelayCommand]
    private async Task PingEngineAsync()
    {
        EnginePipeResponse response = await _pipeClient.PingAsync(500);
        if (response.Ok)
        {
            ClearError();
            LastPingMessage = LocalizationService.Instance.GetString("Status_Connected");
        }
        else
        {
            SetError(response.Error ?? "Offline");
            LastPingMessage = response.Error ?? LocalizationService.Instance.GetString("Status_Standby");
        }
    }

    [RelayCommand]
    private async Task LaunchOrStopEngineAsync()
    {
        if (_processManager.IsEngineDetected())
        {
            await _processManager.StopEngineAsync(_pipeClient);
            SetEngineProcessState(false);
            LastPingMessage = LocalizationService.Instance.GetString("Status_Standby");
            return;
        }

        if (_processManager.TryStartEngine(out string? err))
        {
            ClearError();
            SetEngineProcessState(true);
            LastPingMessage = LocalizationService.Instance.GetString("Status_Connected");
            for (int i = 0; i < 15; i++)
            {
                EnginePipeResponse ping = await _pipeClient.PingAsync(200);
                if (ping.Ok)
                {
                    break;
                }
                await Task.Delay(100);
            }
            await SyncAllFromEngineAsync();
        }
        else
        {
            SetError(err ?? "Launch failed");
            LastPingMessage = err ?? "Launch failed";
        }
    }

    [RelayCommand]
    private async Task RestartEngineAsync()
    {
        (bool ok, string? err) = await _processManager.RestartEngineAsync(_pipeClient);
        if (!ok)
        {
            SetEngineProcessState(false);
            SetError(err ?? "Restart failed");
            return;
        }

        ClearError();
        SetEngineProcessState(true);
        for (int i = 0; i < 15; i++)
        {
            EnginePipeResponse ping = await _pipeClient.PingAsync(200);
            if (ping.Ok)
            {
                break;
            }
            await Task.Delay(100);
        }

        await SyncAllFromEngineAsync();
    }

    [RelayCommand]
    private async Task RefreshDevicesAsync()
    {
        PipeResult<IReadOnlyList<AudioDeviceInfo>> res = await _pipeClient.ListDevicesResultAsync();
        if (!res.Ok)
        {
            SetError(res.Error ?? "Failed to list audio devices.");
            UpdateDeviceEmptyStates();
            return;
        }

        ClearError();
        IReadOnlyList<AudioDeviceInfo> devices = res.Data;
        List<AudioDeviceInfo> nextInputs = [];
        List<AudioDeviceInfo> nextOutputs = [];
        foreach (AudioDeviceInfo dev in devices)
        {
            if (dev.IsInput)
            {
                nextInputs.Add(dev);
            }
            else
            {
                nextOutputs.Add(dev);
            }
        }

        _suppressSync = true;
        try
        {
            ReconcileDeviceCollection(InputDevices, nextInputs);
            ReconcileDeviceCollection(OutputDevices, nextOutputs);
            var targets = nextOutputs.Where(d => !d.Name.Contains("AtrisWave", StringComparison.OrdinalIgnoreCase))
                .Concat(nextInputs.Where(d => d.Name.Contains("AtrisWave", StringComparison.OrdinalIgnoreCase))).ToList();
            targets.Insert(0, new AudioDeviceInfo { Name = LocalizationService.Instance.GetString("Mix_Disconnected") });
            foreach (var bus in OutputBuses)
            {
                string? native = bus.BusId switch { "B1" => "AtrisWave Mic", "B2" => "AtrisWave Stream Mix", _ => null };
                ReconcileDeviceCollection(bus.Targets, targets.Where(d => !d.IsInput ||
                    (native is not null && d.Name.Contains(native, StringComparison.OrdinalIgnoreCase))).ToList());
            }
        }
        finally
        {
            _suppressSync = false;
        }

        UpdateDeviceEmptyStates();
        OnPropertyChanged(nameof(PrimaryOutputBus));
        OnPropertyChanged(nameof(PrimaryMicChannel));
        UpdateHealthCheck();
    }

    private static void ReconcileDeviceCollection(ObservableCollection<AudioDeviceInfo> target, IReadOnlyList<AudioDeviceInfo> incoming)
    {
        var incomingById = new Dictionary<string, AudioDeviceInfo>(StringComparer.OrdinalIgnoreCase);
        foreach (AudioDeviceInfo dev in incoming)
        {
            incomingById[dev.Id] = dev;
        }

        for (int i = target.Count - 1; i >= 0; i--)
        {
            if (!incomingById.ContainsKey(target[i].Id))
            {
                target.RemoveAt(i);
            }
        }

        for (int i = 0; i < incoming.Count; i++)
        {
            AudioDeviceInfo src = incoming[i];
            int existingIdx = -1;
            for (int j = 0; j < target.Count; j++)
            {
                if (string.Equals(target[j].Id, src.Id, StringComparison.OrdinalIgnoreCase))
                {
                    existingIdx = j;
                    break;
                }
            }

            if (existingIdx >= 0)
            {
                AudioDeviceInfo existing = target[existingIdx];
                existing.Name = src.Name;
                existing.IsCapture = src.IsCapture;
                existing.IsDefault = src.IsDefault;
                existing.IsVirtual = src.IsVirtual;
                if (existingIdx != i)
                {
                    target.Move(existingIdx, i);
                }
            }
            else
            {
                target.Insert(i, src);
            }
        }
    }

    [RelayCommand]
    private async Task RefreshV2MixerStateAsync()
    {
        long generation = _editGeneration;
        IReadOnlyList<DynamicChannelModel> channels = await _pipeClient.ListChannelsAsync();
        IReadOnlyList<OutputBusModel> buses = await _pipeClient.ListOutputBusesAsync();
        if (generation != _editGeneration || _disposed) return;
        if (channels.Count == 0 || buses.Count == 0)
        {
            IsMicConfirmed = false;
            SetError(LocalizationService.Instance.GetString("Mix_RequestFailed"));
            return;
        }

        _suppressSync = true;
        try
        {
            if (channels.Count > 0)
            {
                ChatMixBalance = channels[0].ChatMix;
                ReconcileChannelsInPlace(channels);
                AttachChannelHandlers();
            }

            if (buses.Count > 0)
            {
                ReconcileBusesInPlace(buses);
                AttachBusHandlers();
            }
        }
        finally
        {
            _suppressSync = false;
        }

        IsMicMuted = PrimaryMicChannel?.Muted ?? true;
        IsMicConfirmed = PrimaryMicChannel is not null && !IsMicPending;
        RebuildConsoleChannelCollections();
        OnPropertyChanged(nameof(PrimaryOutputBus));
        OnPropertyChanged(nameof(PrimaryMicChannel));
        UpdateHealthCheck();
        UpdateActiveMicDisplayName();
    }

    private void ReconcileChannelsInPlace(IReadOnlyList<DynamicChannelModel> incoming)
    {
        var incomingById = incoming.ToDictionary(c => c.ChannelId);

        for (int i = DynamicChannels.Count - 1; i >= 0; i--)
        {
            if (!incomingById.ContainsKey(DynamicChannels[i].ChannelId))
            {
                DynamicChannels.RemoveAt(i);
            }
        }

        for (int i = 0; i < incoming.Count; i++)
        {
            DynamicChannelModel src = incoming[i];
            DynamicChannelModel? existing = DynamicChannels.FirstOrDefault(c => c.ChannelId == src.ChannelId);
            if (existing is not null)
            {
                existing.Name = src.Name;
                existing.SourceType = src.SourceType;
                existing.SourceReady = src.SourceReady;
                existing.DeviceId = src.DeviceId;
                existing.Color = src.Color;
                existing.IsSystem = src.IsSystem;
                existing.Volume = src.Volume;
                existing.Muted = src.Muted;
                existing.Solo = src.Solo;
                existing.Pan = src.Pan;
                existing.EqLowDb = src.EqLowDb;
                existing.EqMidDb = src.EqMidDb;
                existing.EqHighDb = src.EqHighDb;
                existing.CompEnabled = src.CompEnabled;
                existing.CompThresholdDb = src.CompThresholdDb;
                existing.DuckSourceId = src.DuckSourceId;
                existing.DuckDepthDb = src.DuckDepthDb;
                existing.SendA1 = src.SendA1;
                existing.SendA2 = src.SendA2;
                existing.SendB1 = src.SendB1;
                existing.SendB2 = src.SendB2;

                existing.BoundApps.Clear();
                foreach (string app in src.BoundApps)
                {
                    existing.BoundApps.Add(app);
                }
            }
            else
            {
                DynamicChannels.Insert(Math.Min(i, DynamicChannels.Count), src);
            }
        }
    }

    private void ReconcileBusesInPlace(IReadOnlyList<OutputBusModel> incoming)
    {
        var incomingById = incoming.ToDictionary(b => b.BusId, StringComparer.OrdinalIgnoreCase);

        for (int i = OutputBuses.Count - 1; i >= 0; i--)
        {
            if (!incomingById.ContainsKey(OutputBuses[i].BusId))
            {
                OutputBuses.RemoveAt(i);
            }
        }

        for (int i = 0; i < incoming.Count; i++)
        {
            OutputBusModel src = incoming[i];
            OutputBusModel? existing = OutputBuses.FirstOrDefault(b => string.Equals(b.BusId, src.BusId, StringComparison.OrdinalIgnoreCase));
            if (existing is not null)
            {
                existing.Role = src.Role;
                existing.Name = src.Name;
                existing.DeviceId = src.DeviceId;
                existing.DeviceName = src.DeviceName;
                existing.IsVirtual = src.IsVirtual;
                existing.Volume = src.Volume;
                existing.Muted = src.Muted;
                existing.Active = src.Active;
            }
            else
            {
                OutputBuses.Insert(Math.Min(i, OutputBuses.Count), src);
            }
        }
    }

    [RelayCommand]
    private async Task RefreshSessionsAsync()
    {
        PipeResult<IReadOnlyList<AudioSessionInfo>> res = await _pipeClient.ListSessionsResultAsync();
        if (!res.Ok)
        {
            SetError(res.Error ?? "Failed to list audio sessions.");
            HasNoAudioSessions = AudioSessions.Count == 0;
            return;
        }

        AudioSessions.Clear();
        foreach (AudioSessionInfo session in res.Data)
        {
            AudioSessions.Add(session);
        }
        HasNoAudioSessions = AudioSessions.Count == 0;
        RebuildAppRoutingTrays();
    }

    [RelayCommand]
    private async Task RouteAppAsync(AudioSessionInfo? session)
    {
        if (session is null || session.IsCapture || _suppressSync)
        {
            return;
        }

        if (session.LoopbackCapture)
        {
            var existing = RoutingChannels.FirstOrDefault(c => c.EchoLockedA1A2 &&
                c.BoundApps.Contains(session.AppName, StringComparer.OrdinalIgnoreCase));
            if (existing is not null) return;
            var idle = RoutingChannels.FirstOrDefault(c => c.EchoLockedA1A2 &&
                !c.BoundApps.Any() && string.Equals(c.Name, session.EffectiveLabel, StringComparison.OrdinalIgnoreCase));
            var created = idle is null
                ? await _pipeClient.CreateChannelAsync(session.EffectiveLabel, "process_loopback", "#38BDF8")
                : (Ok: true, ChannelId: idle.ChannelId);
            if (!created.Ok)
            {
                session.LoopbackCapture = false;
                SetError(LocalizationService.Instance.GetString("Mix_CreateFailed"));
                return;
            }
            if (!CheckResponse(await _pipeClient.BindAppToChannelAsync(session.AppName, created.ChannelId)))
            {
                if (idle is null) await _pipeClient.DeleteChannelAsync(created.ChannelId);
                session.LoopbackCapture = false;
            }
            await RefreshV2MixerStateAsync();
            await RefreshRoutingRulesAsync();
            return;
        }
        var previous = RoutingChannels.FirstOrDefault(c => c.EchoLockedA1A2 &&
            c.BoundApps.Contains(session.AppName, StringComparer.OrdinalIgnoreCase));
        if (previous is not null)
        {
            if (!CheckResponse(await _pipeClient.UnbindAppFromChannelAsync(session.AppName, previous.ChannelId)))
            {
                session.LoopbackCapture = true;
                return;
            }
            await RefreshV2MixerStateAsync();
            await RefreshRoutingRulesAsync();
        }
        if (!string.IsNullOrEmpty(session.TargetDeviceId))
            CheckResponse(await _pipeClient.RouteAppAsync(session.Pid, session.TargetDeviceId, false));
    }

    [RelayCommand]
    private async Task RefreshDriverStatusAsync()
    {
        DriverStatusInfo status = await _pipeClient.GetDriverStatusAsync();
        IsDriverInstalled = status.DriverInstalled;
        if (status.FallbackMode == "vad_endpoints_unavailable")
            SetError(LocalizationService.Instance.GetString("Mix_NotReady"));
        DriverStatusKey = status.DriverInstalled ? "Driver_StatusActive" : "Driver_StatusBridge";
    }

    [RelayCommand]
    private async Task RefreshRoutingRulesAsync()
    {
        IReadOnlyList<RoutingRule> rules = await _pipeClient.ListRoutingRulesAsync();
        RoutingRules.Clear();
        foreach (RoutingRule rule in rules)
        {
            RoutingRules.Add(rule);
        }
    }

    public Task BindSessionToDynamicChannelAsync(AudioSessionInfo session, DynamicChannelModel channel)
    {
        ArgumentNullException.ThrowIfNull(session);
        ArgumentNullException.ThrowIfNull(channel);

        string procName = string.IsNullOrWhiteSpace(session.AppName) ? session.EffectiveLabel : session.AppName;
        return DropProcessOnChannelAsync(procName, channel);
    }

    public async Task DropProcessOnChannelAsync(string processName, DynamicChannelModel targetChannel)
    {
        ArgumentNullException.ThrowIfNull(targetChannel);
        if (string.IsNullOrWhiteSpace(processName))
        {
            return;
        }

        string proc = processName.Trim();

        if (targetChannel.IsHardwareInput) return;
        EnginePipeResponse resp = await _pipeClient.BindAppToChannelAsync(proc, targetChannel.ChannelId);
        if (!CheckResponse(resp)) return;
        ClearError();
        await RefreshV2MixerStateAsync();
        await RefreshRoutingRulesAsync();
        await RefreshSessionsAsync();
    }

    [RelayCommand]
    private Task AssignSelectedSessionToChannelAsync(string? channelIdStr)
    {
        if (SelectedAudioSession is null || !Enum.TryParse<MixerChannelId>(channelIdStr, out MixerChannelId channelId))
        {
            return Task.CompletedTask;
        }

        return AssignSessionToChannelAsync(SelectedAudioSession, channelId);
    }

    public async Task AssignSessionToChannelAsync(AudioSessionInfo session, MixerChannelId channelId)
    {
        ArgumentNullException.ThrowIfNull(session);
        string processName = string.IsNullOrWhiteSpace(session.AppName) ? session.EffectiveLabel : session.AppName;
        string channelName = channelId.ToString();

        // Find existing channel matching Game / Chat / Media / Aux, or create one automatically
        DynamicChannelModel? targetCh = DynamicChannels.FirstOrDefault(
            c => !c.IsSystem && !c.IsHardwareInput &&
                 string.Equals(c.Name, channelName, StringComparison.OrdinalIgnoreCase));

        if (targetCh is null)
        {
            string color = channelId switch
            {
                MixerChannelId.Game => "#A855F7",
                MixerChannelId.Chat => "#10B981",
                MixerChannelId.Media => "#F59E0B",
                _ => "#EC4899",
            };
            (bool created, uint newId) = await _pipeClient.CreateChannelAsync(channelName, "app_group", color);
            if (created)
            {
                await RefreshV2MixerStateAsync();
                targetCh = DynamicChannels.FirstOrDefault(c => c.ChannelId == newId);
            }
        }

        if (targetCh is null) SetError(LocalizationService.Instance.GetString("Mix_CreateFailed"));
        else await DropProcessOnChannelAsync(processName, targetCh);
    }

    [RelayCommand]
    private async Task EnableVirtualSystemDefaultAsync()
    {
        EnginePipeResponse resp = await _pipeClient.SetSystemDefaultVirtualAsync(true);
        if (resp.Ok)
        {
            ClearError();
            await RefreshDevicesAsync();
            await RefreshV2MixerStateAsync();
        }
        else
        {
            SetError(resp.Error ?? "Could not set AtrisWave System as default Windows playback device.");
        }
    }

    [RelayCommand]
    private async Task RestorePhysicalSystemDefaultAsync()
    {
        EnginePipeResponse resp = await _pipeClient.SetSystemDefaultVirtualAsync(false);
        if (resp.Ok)
        {
            ClearError();
            await RefreshDevicesAsync();
        }
        else
        {
            SetError(resp.Error ?? "Could not restore physical Windows default playback device.");
        }
    }

    [RelayCommand]
    private async Task InstallVirtualDriverAsync()
    {
        try
        {
            (string? scriptPath, string? driverDir) = FindDriverInstallScript();
            if (scriptPath is null || driverDir is null)
            {
                SetError(LocalizationService.Instance.GetString("Mix_PackageMissing"));
                return;
            }
            var psi = new ProcessStartInfo
            {
                FileName = Path.Combine(Environment.SystemDirectory, "WindowsPowerShell", "v1.0", "powershell.exe"),
                Arguments = $"-NoProfile -NonInteractive -ExecutionPolicy Bypass -File \"{scriptPath}\" -DriverDir \"{driverDir}\"",
                UseShellExecute = true,
                Verb = "runas",
            };
            using var process = Process.Start(psi) ?? throw new InvalidOperationException("PowerShell");
            await process.WaitForExitAsync();
            if (process.ExitCode != 0)
            {
                SetError(LocalizationService.Instance.GetString(process.ExitCode == 3010
                    ? "Mix_Reboot" : "Mix_InstallFailed") + $" ({process.ExitCode})");
                return;
            }
            await RestartEngineAsync();
            if (!IsDriverInstalled) SetError(LocalizationService.Instance.GetString("Mix_NotReady"));
        }
        catch (Exception ex)
        {
            SetError(ex.Message);
        }
    }

    private static (string? ScriptPath, string? DriverDir) FindDriverInstallScript()
    {
        // 1. Installed / portable distribution: <AppDir>\driver\install-vad.ps1
        string bundledDir = Path.Combine(AppContext.BaseDirectory, "driver");
        string bundledScript = Path.Combine(bundledDir, "install-vad.ps1");
        if (File.Exists(bundledScript) && File.Exists(Path.Combine(bundledDir, "AtrisWaveVAD.sys")))
        {
            return (bundledScript, bundledDir);
        }

        return (null, null);
    }

    [RelayCommand]
    private async Task ApplyAllRoutingRulesAsync()
    {
        if (!CheckResponse(await _pipeClient.ApplyRoutingRulesAsync())) return;
        await RefreshV2MixerStateAsync();
        await RefreshSessionsAsync();
    }

    [RelayCommand]
    private async Task DeleteRoutingRuleAsync(RoutingRule? rule)
    {
        if (rule is null || string.IsNullOrWhiteSpace(rule.ProcessName))
        {
            return;
        }

        EnginePipeResponse resp = await _pipeClient.DeleteRoutingRuleAsync(rule.ProcessName);
        if (!CheckResponse(resp)) return;
        RoutingRules.Remove(rule);
        await RefreshV2MixerStateAsync();
        await RefreshSessionsAsync();
    }

    [RelayCommand]
    private async Task SavePresetAsync()
    {
        if (string.IsNullOrWhiteSpace(PresetNameInput))
        {
            return;
        }

        EnginePipeResponse resp = await _pipeClient.SavePresetAsync(PresetNameInput.Trim());
        if (resp.Ok && !Presets.Contains(PresetNameInput.Trim()))
        {
            Presets.Add(PresetNameInput.Trim());
        }
    }

    [RelayCommand]
    private async Task LoadPresetAsync()
    {
        if (string.IsNullOrWhiteSpace(PresetNameInput))
        {
            return;
        }

        await LoadAndSyncPresetAsync(PresetNameInput.Trim());
    }

    private async Task<object?> HandleRpcAsync(string method, JsonElement? parameters)
    {
        switch (method)
        {
            case "get_status":
                return await Application.Current.Dispatcher.InvokeAsync(() =>
                {
                    DynamicChannelModel? mic = PrimaryMicChannel;
                    return (object)new
                    {
                        connected = IsEngineConnected,
                        sample_rate = SampleRate,
                        buffer_frames = BufferFrames,
                        mic_muted = IsMicConfirmed ? mic?.Muted : null,
                    };
                });
            case "toggle_mic_mute":
                bool applied = await Application.Current.Dispatcher.InvokeAsync(() => RequestMuteAsync(1, null)).Task.Unwrap();
                return new { ok = applied, mic_muted = applied ? (bool?)IsMicMuted : null };
            case "set_channel_volume":
                if (parameters is JsonElement pVol &&
                    pVol.TryGetProperty("channel_id", out JsonElement chEl) &&
                    pVol.TryGetProperty("volume", out JsonElement volEl))
                {
                    uint cid = chEl.GetUInt32();
                    float vol = volEl.GetSingle();
                    bool updated = await Application.Current.Dispatcher.InvokeAsync(() =>
                    {
                        DynamicChannelModel? ch = DynamicChannels.FirstOrDefault(c => c.ChannelId == cid);
                        if (ch is null) return false;
                        ch.Volume = Math.Clamp(vol, 0f, 1.5f);
                        return true;
                    });
                    return new { ok = updated };
                }
                return new { ok = false };
            case "set_channel_mute":
                if (parameters is JsonElement pMute &&
                    pMute.TryGetProperty("channel_id", out JsonElement chM) &&
                    pMute.TryGetProperty("muted", out JsonElement mEl))
                {
                    uint cid = chM.GetUInt32();
                    bool muted = mEl.GetBoolean();
                    bool updated = await Application.Current.Dispatcher.InvokeAsync(() => RequestMuteAsync(cid, muted)).Task.Unwrap();
                    return new { ok = updated };
                }
                return new { ok = false };
            case "load_preset":
                if (parameters is JsonElement pPreset && pPreset.TryGetProperty("name", out JsonElement nameEl))
                {
                    string? presetName = nameEl.GetString();
                    if (!string.IsNullOrWhiteSpace(presetName))
                    {
                        bool loaded = await Application.Current.Dispatcher.InvokeAsync(() => LoadAndSyncPresetAsync(presetName)).Task.Unwrap();
                        return new { ok = loaded };
                    }
                }
                return new { ok = false };
            default:
                return new RpcMethodNotFound();
        }
    }

    [RelayCommand]
    private void SelectNav(string? indexStr)
    {
        if (int.TryParse(indexStr, out int idx))
        {
            SelectedNavIndex = idx;
        }
    }

    [RelayCommand]
    private void ApplyMicVoicePreset(string? presetName)
    {
        if (Enum.TryParse<MicVoicePresetId>(presetName, out var preset))
        {
            MicVoicePresets.ApplyPreset(preset, MicDsp);
        }
    }

    [RelayCommand]
    private void SetDenoiseLevel(string? level)
    {
        switch (level)
        {
            case "Light":
                MicDsp.DenoiseEnabled = true;
                MicDsp.DenoiseStrength = 0.20f;
                break;
            case "Medium":
                MicDsp.DenoiseEnabled = true;
                MicDsp.DenoiseStrength = 0.45f;
                break;
            case "Strong":
                MicDsp.DenoiseEnabled = true;
                MicDsp.DenoiseStrength = 0.75f;
                break;
            default:
                MicDsp.DenoiseEnabled = false;
                break;
        }
    }

    public async Task EnsureEngineAutoStartedAsync()
    {
        if (Interlocked.Exchange(ref _startupInitialized, 1) != 0)
        {
            if (!IsEngineConnected || OutputDevices.Count == 0 || InputDevices.Count == 0)
            {
                await SyncAllFromEngineAsync();
            }
            return;
        }

        EnginePipeResponse ping = await _pipeClient.PingAsync(200);
        if (!ping.Ok && !_processManager.IsEngineDetected())
        {
            if (_processManager.TryStartEngine(out string? startErr))
            {
                SetEngineProcessState(true);
                ClearError();
            }
            else
            {
                SetEngineProcessState(false);
                SetError(startErr ?? "AtrisWaveEngine.exe could not be started.");
                return;
            }
        }
        else if (ping.Ok || _processManager.IsEngineDetected())
        {
            SetEngineProcessState(true);
        }

        if (!ping.Ok)
        {
            for (int attempt = 0; attempt < 20; attempt++)
            {
                ping = await _pipeClient.PingAsync(200);
                if (ping.Ok)
                {
                    break;
                }

                await Task.Delay(100);
            }
        }

        if (!ping.Ok)
        {
            SetError(ping.Error ?? "Engine did not respond on control pipe.");
        }
        else
        {
            ClearError();
        }

        await SyncAllFromEngineAsync();
        _ = CheckForUpdatesDelayedAsync();
    }

    [RelayCommand]
    private async Task SyncAllFromEngineAsync()
    {
        if (_isSyncingFromEngine)
        {
            return;
        }

        _isSyncingFromEngine = true;
        _lastAutoSyncUtc = DateTime.UtcNow;
        try
        {
            await RefreshDevicesAsync();
            await RefreshV2MixerStateAsync();
            await RefreshSessionsAsync();
            await RefreshDriverStatusAsync();
            await RefreshRoutingRulesAsync();

            await SyncMicAsync();

            if (OutputDevices.Count > 0 && InputDevices.Count > 0)
            {
                _autoSyncBackoffSeconds = 2.0;
            }
            else
            {
                _autoSyncBackoffSeconds = Math.Min(30.0, _autoSyncBackoffSeconds * 2.0);
            }

            OnPropertyChanged(nameof(PrimaryOutputBus));
            OnPropertyChanged(nameof(PrimaryMicChannel));
        }
        catch (Exception ex)
        {
            SetError(ex.Message);
        }
        finally
        {
            _isSyncingFromEngine = false;
        }
    }

    private async Task CheckForUpdatesDelayedAsync()
    {
        await Task.Delay(2000);
        if (!_disposed)
        {
            await CheckForUpdatesAsync();
        }
    }

    private static string ResolveAppVersion()
    {
        string? info = Assembly.GetEntryAssembly()?
            .GetCustomAttribute<AssemblyInformationalVersionAttribute>()?
            .InformationalVersion;
        if (!string.IsNullOrWhiteSpace(info))
        {
            int plus = info.IndexOf('+');
            return plus >= 0 ? info[..plus] : info;
        }

        return "0.1.5";
    }

    [RelayCommand]
    private void OpenChannelDrawer(DynamicChannelModel? channel)
    {
        if (channel is null) return;
        if (IsChannelDrawerOpen && ReferenceEquals(SelectedDrawerChannel, channel))
        {
            IsChannelDrawerOpen = false;
            return;
        }

        SelectedDrawerChannel = channel;
        IsChannelDrawerOpen = true;
    }

    [RelayCommand]
    private void CloseChannelDrawer() => IsChannelDrawerOpen = false;

    [RelayCommand]
    private async Task FocusSpectrumOnChannelAsync(DynamicChannelModel? channel)
    {
        if (channel is null) return;
        await _pipeClient.SetSpectrumSourceAsync(channel.ChannelId);
    }

    [RelayCommand]
    private void BrowseSoundboardWav(SoundboardPadModel? pad)
    {
        if (pad is null) return;
        var dlg = new OpenFileDialog { Filter = "WAV Audio (*.wav)|*.wav|All Files (*.*)|*.*" };
        if (dlg.ShowDialog() == true)
        {
            pad.FilePath = dlg.FileName;
            if (string.IsNullOrWhiteSpace(pad.Title) || pad.Title.StartsWith("Pad "))
            {
                pad.Title = Path.GetFileNameWithoutExtension(dlg.FileName);
            }
        }
    }

    [RelayCommand]
    private async Task PlaySoundboardPadAsync(SoundboardPadModel? pad)
    {
        if (pad is null || !pad.HasFile) return;
        await _pipeClient.PlaySoundboardAsync(pad.FilePath, pad.Gain, pad.SendA1, pad.SendB1, pad.SendB2, pad.Loop);
    }

    [RelayCommand]
    private async Task StopAllSoundboardAsync()
        => await _pipeClient.StopSoundboardAsync(-1);

    [RelayCommand]
    private void ToggleA1A2QuickOutput()
    {
        if (OutputBuses.Count < 2) return;
        bool a1Muted = OutputBuses[0].Muted;
        OutputBuses[0].Muted = !a1Muted;
        OutputBuses[1].Muted = a1Muted;
    }

    [RelayCommand]
    private async Task CheckForUpdatesAsync()
    {
        UpdateCheckResult res = await GitHubUpdateChecker.CheckForUpdatesAsync(CurrentAppVersion);
        if (!res.Success)
        {
            UpdateStatusText = res.Error ?? LocalizationService.Instance.GetString("Status_Standby");
            IsUpdateAvailable = false;
            CanDownloadUpdate = false;
            return;
        }

        IsUpdateAvailable = res.UpdateAvailable;
        _updateLatestVersion = res.LatestVersion;
        UpdateReleaseUrl = res.ReleaseUrl;
        UpdateInstallerUrl = res.InstallerDownloadUrl ?? string.Empty;
        UpdateChecksumsUrl = res.ChecksumsDownloadUrl ?? string.Empty;
        UpdateReleaseNotes = res.ReleaseNotes ?? string.Empty;
        CanDownloadUpdate = res.UpdateAvailable && !string.IsNullOrWhiteSpace(UpdateInstallerUrl);
        UpdateStatusText = res.UpdateAvailable
            ? $"{LocalizationService.Instance.GetString("Update_Available")} {res.LatestVersion}"
            : LocalizationService.Instance.GetString("Update_UpToDate");
    }

    [RelayCommand]
    private async Task DownloadAndInstallUpdateAsync()
    {
        if (IsDownloadingUpdate || string.IsNullOrWhiteSpace(UpdateInstallerUrl))
        {
            return;
        }

        IsDownloadingUpdate = true;
        UpdateDownloadProgress = 0;
        UpdateStatusText = LocalizationService.Instance.GetString("Update_Downloading");

        try
        {
            var progress = new Progress<double>(p => UpdateDownloadProgress = p * 100.0);
            string tagForFile = string.IsNullOrWhiteSpace(_updateLatestVersion) ? CurrentAppVersion : _updateLatestVersion;
            string installerPath = await AppUpdaterService.DownloadAndVerifyInstallerAsync(
                UpdateInstallerUrl,
                string.IsNullOrWhiteSpace(UpdateChecksumsUrl) ? null : UpdateChecksumsUrl,
                tagForFile,
                progress);

            await ShutdownEngineOnExitAsync();
            Process.Start(new ProcessStartInfo { FileName = installerPath, UseShellExecute = true });
            Application.Current?.Shutdown();
        }
        catch (Exception ex)
        {
            UpdateStatusText = ex.Message;
        }
        finally
        {
            IsDownloadingUpdate = false;
        }
    }

    [RelayCommand]
    private void OpenUpdateRelease()
    {
        if (UpdateReleaseUrl.StartsWith("https://github.com/", StringComparison.OrdinalIgnoreCase))
        {
            Process.Start(new ProcessStartInfo { FileName = UpdateReleaseUrl, UseShellExecute = true });
        }
    }

    private static ObservableCollection<SoundboardPadModel> CreateDefaultSoundboardPads()
    {
        string[] palette = ["#38BDF8", "#A855F7", "#10B981", "#F59E0B", "#EC4899", "#06B6D4"];
        var list = new ObservableCollection<SoundboardPadModel>();
        for (int i = 0; i < 12; i++)
        {
            list.Add(new SoundboardPadModel
            {
                PadIndex = i,
                Title = $"Pad {i + 1}",
                AccentColor = palette[i % palette.Length],
            });
        }
        return list;
    }

    public async Task ShutdownEngineOnExitAsync()
        => await _processManager.StopEngineAsync(_pipeClient);

    public void Dispose()
    {
        if (_disposed)
        {
            return;
        }

        _disposed = true;
        LocalizationService.Instance.PropertyChanged -= OnLocalizationPropertyChanged;
        MicDsp.PropertyChanged -= OnMicDspPropertyChanged;
        foreach (DynamicChannelModel ch in DynamicChannels)
        {
            ch.PropertyChanged -= OnDynamicChannelPropertyChanged;
        }
        foreach (OutputBusModel bus in OutputBuses)
        {
            bus.PropertyChanged -= OnOutputBusPropertyChanged;
        }

        _telemetryTimer.Stop();
        _telemetryTimer.Tick -= OnTelemetryTick;
        _sessionPollTimer.Stop();
        _sessionPollTimer.Tick -= OnSessionPollTick;
        _micDspDebounceTimer.Stop();
        _micDspDebounceTimer.Tick -= OnMicDspDebounceTick;
        _mixDebounceTimer.Stop();
        _mixDebounceTimer.Tick -= OnMixDebounceTick;

        _telemetryReader.Dispose();
        _pipeClient.Dispose();
        _processManager.Dispose();
        _rpcServer.Dispose();
    }
}
