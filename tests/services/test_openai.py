from pathlib import Path
import json
import shutil
import subprocess
import tempfile
import unittest
import wave


class OpenAITranscription(unittest.TestCase):
    def test_openai_dispatch_routes_only_the_openai_credential(self):
        # Replace the native credential store in an isolated layout. Reading its empty slot
        # must stop the real entry point before the HTTP client is constructed.
        with tempfile.TemporaryDirectory(prefix="voice-review-openai-") as directory:
            root = Path(directory)
            repo = Path(__file__).resolve().parents[2]
            services = root / "src/services"
            services.mkdir(parents=True)
            (root / "scripts").mkdir()
            entry = root / "scripts/review-tools.ps1"
            shutil.copyfile(repo / "scripts/review-tools.ps1", entry)
            for name in ("ReviewAudio.cs", "Transcription.ps1", "CloudTranscription.ps1"):
                shutil.copyfile(repo / "src/services" / name, services / name)
            (services / "Credentials.cs").write_text("""
                namespace VoiceReview {
                    public static class Credentials {
                        public static void Set(string provider, string key) {
                            if (provider != "OpenAI" || key != "fixture") throw new System.Exception("wrong slot");
                        }
                        public static string Get(string provider) {
                            if (provider != "OpenAI") throw new System.Exception("wrong slot");
                            return null;
                        }
                    }
                }
            """, encoding="utf-8")
            request, result = root / "request.json", root / "result.json"
            sample = root / "synthetic.wav"
            with wave.open(str(sample), "wb") as stream:
                stream.setparams((1, 2, 16000, 0, "NONE", "not compressed"))
                stream.writeframes(bytes(3200))
            request.write_text(json.dumps(dict(provider="openai", input="stdin", wave=str(sample))),
                               encoding="utf-8")
            for action in ("SetKey", "Transcribe"):
                proc = subprocess.run(
                    ["powershell.exe", "-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass",
                     "-File", str(entry), "-Action", action, "-Request", str(request), "-Result", str(result)],
                    input=b"fixture\n", capture_output=True, timeout=20)
                data = json.loads(result.read_text(encoding="utf-8-sig"))
                self.assertEqual(proc.returncode == 0, action == "SetKey", data)
                self.assertNotIn("fixture", str(data))
                if action == "Transcribe":
                    self.assertIn("OpenAI API Key", data["error"])

    def test_openai_multipart_and_resume(self):
        with tempfile.TemporaryDirectory(prefix="voice-review-openai-") as directory:
            sample = Path(directory) / "synthetic.wav"
            with wave.open(str(sample), "wb") as stream:
                stream.setparams((1, 2, 16000, 0, "NONE", "not compressed"))
                stream.writeframes(bytes(2 * (110 * 16000 + 1)))
            result = subprocess.run(
                ["powershell.exe", "-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass",
                 "-File", str(Path(__file__).with_name("openai-fixture.ps1")), str(sample),
                 str(Path(directory) / "openai.json")],
                capture_output=True, timeout=30)
            self.assertEqual(result.returncode, 0, result.stderr.decode(errors="replace"))
            self.assertIn(b"PASS OpenAI", result.stdout)
