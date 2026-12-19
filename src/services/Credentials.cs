using System;
using System.ComponentModel;
using System.Runtime.InteropServices;
using System.Text;

namespace VoiceReview {
    public static class Credentials {
        public static string TargetFor(string provider) {
            if (String.Equals(provider, "openai", StringComparison.OrdinalIgnoreCase))
                return "VoiceReview/OpenAI-ASR";
            if (String.Equals(provider, "deepseek", StringComparison.OrdinalIgnoreCase))
                return "VoiceReview/DeepSeek-ASR";
            throw new ArgumentException("Unknown transcription provider.");
        }
        [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
        struct Credential {
            public uint Flags, Type;
            public string TargetName, Comment;
            public System.Runtime.InteropServices.ComTypes.FILETIME LastWritten;
            public uint CredentialBlobSize;
            public IntPtr CredentialBlob;
            public uint Persist, AttributeCount;
            public IntPtr Attributes;
            public string TargetAlias, UserName;
        }
        [DllImport("advapi32.dll", EntryPoint="CredWriteW", CharSet=CharSet.Unicode, SetLastError=true)]
        static extern bool Write(ref Credential cred, uint flags);
        [DllImport("advapi32.dll", EntryPoint="CredReadW", CharSet=CharSet.Unicode, SetLastError=true)]
        static extern bool Read(string target, uint type, uint flags, out IntPtr cred);
        [DllImport("advapi32.dll")] static extern void CredFree(IntPtr cred);

        public static void Set(string key) { Set("deepseek", key); }
        public static void Set(string provider, string key) {
            if (String.IsNullOrWhiteSpace(key) || key.Length > 1280 || key.IndexOfAny(new char[]{'\r','\n','\0'}) >= 0)
                throw new ArgumentException("Invalid API key.");
            var secret = Marshal.StringToCoTaskMemUni(key);
            try {
                var cred = new Credential { Type=1, TargetName=TargetFor(provider), Persist=2, UserName=provider,
                    CredentialBlob=secret, CredentialBlobSize=(uint)Encoding.Unicode.GetByteCount(key) };
                if (!Write(ref cred, 0)) throw new Win32Exception(Marshal.GetLastWin32Error());
            } finally { Marshal.ZeroFreeCoTaskMemUnicode(secret); }
        }
        public static string Get() { return Get("deepseek"); }
        public static string Get(string provider) {
            IntPtr handle;
            if (!Read(TargetFor(provider), 1, 0, out handle)) {
                int code = Marshal.GetLastWin32Error();
                if (code == 1168) return null;
                throw new Win32Exception(code);
            }
            try {
                var cred = (Credential)Marshal.PtrToStructure(handle, typeof(Credential));
                return Marshal.PtrToStringUni(cred.CredentialBlob, (int)cred.CredentialBlobSize / 2);
            } finally { CredFree(handle); }
        }
    }
}
