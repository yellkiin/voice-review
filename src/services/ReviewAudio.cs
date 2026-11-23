using System;
using System.IO;
using System.Text;

namespace VoiceReview {
    // The recorder and all services share sample coordinates in 16 kHz mono PCM16.
    public sealed class ReviewAudio : IDisposable {
        readonly BinaryReader reader;
        long remaining;
        public long Samples { get; private set; }

        public ReviewAudio(string path) {
            reader = new BinaryReader(File.Open(path, FileMode.Open, FileAccess.Read, FileShare.Read));
            try { ReadHeader(); } catch { reader.Dispose(); throw; }
        }

        string FourCC() {
            return Encoding.ASCII.GetString(reader.ReadBytes(4));
        }

        void ReadHeader() {
            Stream stream = reader.BaseStream;
            if (FourCC() != "RIFF") throw new InvalidDataException("Expected RIFF WAV.");
            long end = 8L + reader.ReadUInt32();
            if (FourCC() != "WAVE" || end > stream.Length) throw new InvalidDataException("Incomplete WAV.");
            bool formatted = false;
            while (stream.Position + 8 <= end) {
                string kind = FourCC();
                long size = reader.ReadUInt32();
                long next = stream.Position + size + (size & 1);
                if (next > end) throw new InvalidDataException("Truncated WAV chunk.");
                if (kind == "fmt ") {
                    if (size < 16 || reader.ReadUInt16() != 1 || reader.ReadUInt16() != 1 ||
                        reader.ReadUInt32() != 16000 || reader.ReadUInt32() != 32000 ||
                        reader.ReadUInt16() != 2 || reader.ReadUInt16() != 16)
                        throw new InvalidDataException("Expected 16 kHz mono PCM16 WAV.");
                    formatted = true;
                } else if (kind == "data") {
                    if (!formatted || size == 0 || (size & 1) != 0)
                        throw new InvalidDataException("Invalid PCM16 sample interval.");
                    remaining = size;
                    Samples = size / 2;
                    return;
                }
                stream.Position = next;
            }
            throw new InvalidDataException("Missing WAV data.");
        }

        public byte[] NextChunk() {
            const int maxPcm = 110 * 16000 * 2;
            if (remaining == 0) return null;
            int length = (int)Math.Min(remaining, maxPcm);
            byte[] result = new byte[44 + length];
            using (var memory = new MemoryStream(result))
            using (var writer = new BinaryWriter(memory)) {
                writer.Write(Encoding.ASCII.GetBytes("RIFF")); writer.Write(length + 36);
                writer.Write(Encoding.ASCII.GetBytes("WAVEfmt ")); writer.Write(16);
                writer.Write((ushort)1); writer.Write((ushort)1); writer.Write(16000);
                writer.Write(32000); writer.Write((ushort)2); writer.Write((ushort)16);
                writer.Write(Encoding.ASCII.GetBytes("data")); writer.Write(length);
                int written = 0;
                while (written < length) {
                    int count = reader.Read(result, 44 + written, length - written);
                    if (count == 0) throw new EndOfStreamException();
                    written += count;
                }
            }
            remaining -= length;
            if (result.Length > 8 * 1024 * 1024) throw new InvalidDataException("ASR upload exceeds 8 MiB.");
            return result;
        }
        public void Dispose() { reader.Dispose(); }
    }
}
