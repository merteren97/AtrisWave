using System.Windows;
using System.Windows.Controls;
using AtrisWave.UI.ViewModels;

namespace AtrisWave.UI.Views;

public partial class MicStudioView : UserControl
{
    private MainViewModel? _spectrumSource;

    public MicStudioView()
    {
        InitializeComponent();
        DataContextChanged += (_, _) => UpdateSpectrumSource();
        IsVisibleChanged += (_, _) => UpdateSpectrumSource();
        Loaded += (_, _) => UpdateSpectrumSource();
        Unloaded += (_, _) => SubscribeTo(null);
    }

    private void UpdateSpectrumSource()
        => SubscribeTo(IsLoaded && IsVisible ? DataContext as MainViewModel : null);

    private void SubscribeTo(MainViewModel? vm)
    {
        if (ReferenceEquals(vm, _spectrumSource)) return;
        if (_spectrumSource is not null)
        {
            _spectrumSource.SpectrumUpdated -= OnSpectrumUpdated;
        }

        _spectrumSource = vm;
        if (vm is null) return;
        vm.SpectrumUpdated += OnSpectrumUpdated;
        // The mixer can move the shared analyzer to a different channel.
        if (vm.IsEngineConnected && vm.PrimaryMicChannel is { } mic &&
            vm.FocusSpectrumOnChannelCommand.CanExecute(mic))
        {
            vm.FocusSpectrumOnChannelCommand.Execute(mic);
        }
    }

    private void OnSpectrumUpdated(object? sender, EventArgs e)
    {
        if (!IsVisible)
        {
            return;
        }

        if (EqCurve.IsVisible)
        {
            EqCurve.RefreshSpectrum();
        }

        if (SimpleEqCurve.IsVisible)
        {
            SimpleEqCurve.RefreshSpectrum();
        }
    }
}
