using System.IO.Pipes;
using System.Text;
using AtrisWave.Core.Ipc;
using AtrisWave.Core.Models;
using Xunit;

namespace AtrisWave.Core.Tests;

public sealed class EnginePipeClientTests
{
    [Fact]
    public async Task MixerSnapshotAndMixOnlyRequest_KeepSendsAndEffects()
    {
        string pipeName = $"AtrisWaveMockMix_{Guid.NewGuid():N}";
        using var client = new EnginePipeClient(pipeName, TimeSpan.FromSeconds(2));
        using var server = new NamedPipeServerStream(pipeName, PipeDirection.InOut, 1, PipeTransmissionMode.Byte, PipeOptions.Asynchronous);
        using var timeout = new CancellationTokenSource(TimeSpan.FromSeconds(5));
        async Task<string> Exchange(string result)
        {
            await server.WaitForConnectionAsync(timeout.Token);
            using var reader = new StreamReader(server, Encoding.UTF8, leaveOpen: true);
            string request = (await reader.ReadLineAsync(timeout.Token))!;
            await server.WriteAsync(Encoding.UTF8.GetBytes(result + "\n"), timeout.Token);
            await server.FlushAsync(timeout.Token);
            return request;
        }

        var reading = Exchange("""{"id":1,"ok":true,"result":{"channels":[{"channel_id":3,"name":"Chat","source_ready":true,"chatmix":-0.5,"send_a1":true,"send_b2":false,"comp_enabled":true,"eq_mid1_db":3.5,"duck_source_id":1}]}}""");
        var ch = Assert.Single(await client.ListChannelsAsync());
        Assert.Contains("list_channels", await reading);
        Assert.True(ch.SourceReady);
        Assert.Equal(-0.5f, ch.ChatMix);
        Assert.Equal("A1", ch.SendSummary);
        ch.SendB2 = true;
        Assert.Equal("A1  ·  B2", ch.SendSummary);
        Assert.True(ch.CompEnabled);
        Assert.Equal(3.5f, ch.EqMidDb);
        Assert.Equal(1, ch.DuckSourceId);

        server.Disconnect();
        var writing = Exchange("""{"id":2,"ok":true,"result":{}}""");
        Assert.True((await client.SetChannelDspAsync(3, 0.5f, true, false)).Ok);
        string command = await writing;
        Assert.Contains("set_channel_mix", command);
        Assert.DoesNotContain("eq_enabled", command);
        Assert.Contains("\"muted\":true", command);
    }

    [Fact]
    public void MicSnapshot_RestoresInputAndMonitorWithoutChangingEffects()
    {
        var original = new MicDspSettings { DirectMonitor = false, InputChannel = 2, DuckingEnabled = true,
            DuckingDepthDb = -9f, CompEnabled = true, EqLowDb = 2f };
        var mirror = new MicDspSettings { DirectMonitor = true };
        mirror.ApplySnapshot(original.ToWireDto());
        mirror.EqLowDb = 3f;
        var request = mirror.ToWireDto();
        Assert.Equal(2, request.InputChannel);
        Assert.False(request.DirectMonitor);
        Assert.True(request.DuckingEnabled);
        Assert.Equal(-9f, request.DuckingDepthDb);
        Assert.True(request.CompEnabled);
    }

    [Fact]
    public async Task ListDevicesResultAsync_ReturnsError_WhenPipeOffline()
    {
        string pipeName = $"AtrisWaveMissingPipe_{Guid.NewGuid():N}";
        using var client = new EnginePipeClient(pipeName, TimeSpan.FromMilliseconds(150));

        PipeResult<IReadOnlyList<AudioDeviceInfo>> res = await client.ListDevicesResultAsync();

        Assert.False(res.Ok);
        Assert.Empty(res.Data);
        Assert.False(string.IsNullOrWhiteSpace(res.Error));
        Assert.Equal(res.Error, client.LastError);
    }

    [Fact]
    public async Task PingAsync_WithShortTimeout_FailsFast()
    {
        string pipeName = $"AtrisWaveMissingPipe_{Guid.NewGuid():N}";
        using var client = new EnginePipeClient(pipeName, TimeSpan.FromSeconds(5));

        var sw = System.Diagnostics.Stopwatch.StartNew();
        EnginePipeResponse resp = await client.PingAsync(120);
        sw.Stop();

        Assert.False(resp.Ok);
        Assert.True(sw.ElapsedMilliseconds < 1500, $"Expected fast timeout, took {sw.ElapsedMilliseconds}ms");
    }

    [Fact]
    public async Task ListDevicesResultAsync_ParsesDevicesAndClearsLastError()
    {
        string pipeName = $"AtrisWaveMockPipe_{Guid.NewGuid():N}";
        using var server = new NamedPipeServerStream(pipeName, PipeDirection.InOut, 1, PipeTransmissionMode.Byte, PipeOptions.Asynchronous);

        Task serverTask = Task.Run(async () =>
        {
            await server.WaitForConnectionAsync();
            using var reader = new StreamReader(server, Encoding.UTF8, leaveOpen: true);
            _ = await reader.ReadLineAsync();
            const string reply = "{\"id\":1,\"ok\":true,\"result\":{\"devices\":[{\"id\":\"mic-1\",\"name\":\"Studio Mic\",\"is_capture\":true,\"is_default\":true,\"is_virtual\":false}]}}\n";
            byte[] bytes = Encoding.UTF8.GetBytes(reply);
            await server.WriteAsync(bytes);
            await server.FlushAsync();
        });

        using var client = new EnginePipeClient(pipeName, TimeSpan.FromSeconds(2));
        PipeResult<IReadOnlyList<AudioDeviceInfo>> res = await client.ListDevicesResultAsync();
        await serverTask;

        Assert.True(res.Ok);
        Assert.Null(res.Error);
        Assert.Null(client.LastError);
        Assert.Single(res.Data);
        Assert.Equal("Studio Mic", res.Data[0].Name);
        Assert.True(res.Data[0].IsInput);
    }

    [Fact]
    public async Task ListDevicesResultAsync_ReturnsError_OnMalformedJson()
    {
        string pipeName = $"AtrisWaveBadJsonPipe_{Guid.NewGuid():N}";
        using var server = new NamedPipeServerStream(pipeName, PipeDirection.InOut, 1, PipeTransmissionMode.Byte, PipeOptions.Asynchronous);

        Task serverTask = Task.Run(async () =>
        {
            await server.WaitForConnectionAsync();
            using var reader = new StreamReader(server, Encoding.UTF8, leaveOpen: true);
            _ = await reader.ReadLineAsync();
            byte[] bytes = Encoding.UTF8.GetBytes("{not-valid-json\n");
            await server.WriteAsync(bytes);
            await server.FlushAsync();
        });

        using var client = new EnginePipeClient(pipeName, TimeSpan.FromSeconds(2));
        PipeResult<IReadOnlyList<AudioDeviceInfo>> res = await client.ListDevicesResultAsync();
        await serverTask;

        Assert.False(res.Ok);
        Assert.Empty(res.Data);
        Assert.False(string.IsNullOrWhiteSpace(res.Error));
    }
}
