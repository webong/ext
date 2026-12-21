using System.Security.Cryptography;
using System.Text;
using EXT.IO.Guest;
using Webong.Ext.System.Windows;

internal sealed class WasapiAudioBackend : IAudioSessionBackend
{
    public IReadOnlyList<AudioRoute> List()
    {
        var routes = new List<AudioRoute>();
        foreach (var endpoint in SystemAudio.Endpoints())
        {
            if (endpoint.Direction == AudioEndpointDirection.Capture)
            {
                routes.Add(Route("microphone", endpoint, endpoint.Direction));
            }
            else
            {
                routes.Add(Route("output", endpoint, endpoint.Direction));
                routes.Add(Route("loopback", endpoint, AudioEndpointDirection.Capture, loopback: true));
            }
        }
        return routes;
    }

    private static AudioRoute Route(string kind, AudioEndpoint endpoint, AudioEndpointDirection direction, bool loopback = false)
    {
        var digest = SHA256.HashData(Encoding.UTF8.GetBytes(endpoint.Id));
        var label = loopback ? "System audio on " + endpoint.Name : endpoint.Name;
        if (Wire.Utf8Length(label) is < 1 or > 256) label = kind;
        return new AudioRoute(kind + ":" + Convert.ToHexString(digest.AsSpan(0, 16)).ToLowerInvariant(),
                              label, direction, endpoint.Id, loopback);
    }

    public IAudioSessionStream Open(AudioRoute route, int maxPacketBytes, int durationMs, Action ended) =>
        route.Direction == AudioEndpointDirection.Playback
        ? new Output(SystemAudio.Playback(route.NativeId))
        : new Input(route, maxPacketBytes, durationMs, ended);

    private sealed class Output(SystemAudioPlayback playback) : IAudioSessionStream
    {
        public byte[]? Read() => throw new RemoteError("unsupported", "output cannot capture");
        public void Write(byte[] packet) => playback.Write(packet);
        public void Dispose() => playback.Dispose();
    }

    private sealed class Input : IAudioSessionStream
    {
        private readonly object gate = new();
        private readonly byte[] queue;
        private readonly int packetBytes;
        private readonly SystemAudioCapture capture;
        private int size;
        private bool disposed;
        private bool stopped;

        internal Input(AudioRoute route, int packetBytes, int durationMs, Action ended)
        {
            this.packetBytes = packetBytes;
            queue = new byte[packetBytes * 4];
            var limits = new AudioCaptureLimits(TimeSpan.FromMilliseconds(durationMs), AudioCaptureLimits.MaximumBytes);
            capture = SystemAudio.CapturePcm16(route.NativeId, route.Loopback, limits);
            capture.Samples += Offer;
            capture.Stopped += _ =>
            {
                lock (gate)
                {
                    stopped = true;
                    size = 0;
                }
                ended();
            };
            try { capture.Start(); }
            catch
            {
                capture.Dispose();
                throw;
            }
        }

        private void Offer(ReadOnlyMemory<byte> memory)
        {
            var sample = memory.Span;
            lock (gate)
            {
                if (disposed || stopped || sample.Length % 4 != 0) return;
                var length = Math.Min(sample.Length, queue.Length);
                var keep = Math.Min(size, queue.Length - length);
                queue.AsSpan(size - keep, keep).CopyTo(queue);
                sample[^length..].CopyTo(queue.AsSpan(keep));
                size = keep + length;
            }
        }

        public byte[]? Read()
        {
            lock (gate)
            {
                if (stopped || disposed) throw new RemoteError("not_found", "capture ended");
                if (size == 0) return null;
                var count = Math.Min(size, packetBytes);
                var packet = queue.AsSpan(0, count).ToArray();
                queue.AsSpan(count, size - count).CopyTo(queue);
                size -= count;
                return packet;
            }
        }

        public void Write(byte[] packet) => throw new RemoteError("unsupported", "input cannot play");

        public void Dispose()
        {
            lock (gate)
            {
                if (disposed) return;
                disposed = true;
                Array.Clear(queue);
                size = 0;
            }
            capture.Dispose();
        }
    }
}
