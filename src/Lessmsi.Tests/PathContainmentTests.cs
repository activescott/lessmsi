using System.Text;
using LessMsi.Msi;
using Xunit;

namespace LessMsi.Tests
{
    public class PathContainmentTests
    {
        private const string BaseDir = @"C:\out";

        private static string Expected(params string[] segments)
        {
            var sep = System.IO.Path.DirectorySeparatorChar.ToString();
            return BaseDir + sep + string.Join(sep, segments);
        }

        [Theory]
        [InlineData(@"C:\Users\victim\AppData\Roaming\Microsoft\Windows\Start Menu\Programs\Startup\evil.exe")]
        [InlineData(@"C:/Users/victim/evil.exe")]
        [InlineData(@"C:evil.exe")]
        [InlineData(@"\\server\share\evil.exe")]
        [InlineData(@"\\?\C:\evil.exe")]
        [InlineData(@"\\.\C:\evil.exe")]
        [InlineData(@"\evil.exe")]
        [InlineData(@"/etc/evil")]
        [InlineData(@"..\evil.exe")]
        [InlineData(@"../evil.exe")]
        [InlineData(@"..")]
        [InlineData(@".")]
        [InlineData(@"...")]
        [InlineData(@".. ")]
        [InlineData(@" ")]
        [InlineData(@"")]
        [InlineData(null)]
        [InlineData(@"sub\evil.exe")]
        [InlineData(@"sub/evil.exe")]
        [InlineData(@"file.txt:stream")]
        [InlineData(@"CON")]
        [InlineData(@"nul.txt")]
        [InlineData(@"COM1")]
        [InlineData(@"lpt1 .log")]
        [InlineData("LPT\u00b9")]
        [InlineData(@"conout$")]
        [InlineData("evil.exe\0.txt")]
        [InlineData("tab\there")]
        public void FileNameIsRefused(string fileName)
        {
            Assert.Throws<UnsafePathException>(() => PathContainment.CombineFileName(BaseDir, fileName));
        }

        [Theory]
        [InlineData(@"readme.txt")]
        [InlineData(@"My File (1).txt")]
        [InlineData("\u00dcn\u00efc\u00f8d\u00e9.dll")]
        [InlineData(@".hidden")]
        [InlineData(@"..foo")]
        [InlineData(@"foo..")]
        [InlineData(@"file.")]
        [InlineData(@"Contoso Inc.")]
        [InlineData(@"CONSOLE.dll")]
        [InlineData(@"NULL.txt")]
        [InlineData(@"COM10")]
        [InlineData(@"vcredis1.cab")]
        public void OrdinaryFileNameIsAllowed(string fileName)
        {
            Assert.Equal(Expected(fileName), PathContainment.CombineFileName(BaseDir, fileName));
        }

        [Fact]
        public void BaseDirectoryWithTrailingSeparatorIsNotDoubled()
        {
            var baseDir = BaseDir + System.IO.Path.DirectorySeparatorChar;
            Assert.Equal(Expected("readme.txt"), PathContainment.CombineFileName(baseDir, "readme.txt"));
        }

        [Fact]
        public void RefusalMessageSaysWhatAndWhy()
        {
            var e = Assert.Throws<UnsafePathException>(() => PathContainment.CombineFileName(BaseDir, @"C:\Windows\evil.dll"));
            Assert.Contains(@"C:\Windows\evil.dll", e.Message);
            Assert.Contains("':'", e.Message);

            e = Assert.Throws<UnsafePathException>(() => PathContainment.CombineRelativePath(BaseDir, @"\\server\share"));
            Assert.Contains(@"\\server\share", e.Message);
            Assert.Contains("rooted", e.Message);

            e = Assert.Throws<UnsafePathException>(() => PathContainment.CombineRelativePath(BaseDir, @"SourceDir\..\..\Startup"));
            Assert.Contains(@"SourceDir\..\..\Startup", e.Message);
            Assert.Contains("'..'", e.Message);
        }

        [Fact]
        public void RefusalMessageEscapesControlCharacters()
        {
            var e = Assert.Throws<UnsafePathException>(() => PathContainment.CombineFileName(BaseDir, "evil\u001b[2J.txt"));
            Assert.DoesNotContain(e.Message, c => c < ' ');
            Assert.Contains(@"evil\u001b[2J.txt", e.Message);

            e = Assert.Throws<UnsafePathException>(() => PathContainment.CombineRelativePath(BaseDir, "SourceDir\\\u001b]0;title\u0007"));
            Assert.DoesNotContain(e.Message, c => c < ' ');
            Assert.Contains(@"SourceDir\\u001b]0;title\u0007", e.Message);
        }

        [Theory]
        [InlineData(@"C:\Startup")]
        [InlineData(@"C:Startup")]
        [InlineData(@"\\server\share")]
        [InlineData(@"\\?\C:\Startup")]
        [InlineData(@"\\?\UNC\server\share")]
        [InlineData(@"\Startup")]
        [InlineData(@"/Startup")]
        [InlineData(@"..")]
        [InlineData(@"..\Startup")]
        [InlineData(@"SourceDir\..\..\Startup")]
        [InlineData(@"SourceDir/../../Startup")]
        [InlineData(@"SourceDir\../Startup")]
        [InlineData(@"SourceDir/..\..\Startup")]
        [InlineData(@"SourceDir\PFiles\..")]
        [InlineData(@"SourceDir\..\")]
        [InlineData(@"SourceDir\...\x")]
        [InlineData(@"SourceDir\.. \x")]
        [InlineData(@"SourceDir\ \x")]
        [InlineData(@"SourceDir\C:\x")]
        [InlineData(@"SourceDir\dir:stream")]
        [InlineData(@"SourceDir\CON\x")]
        [InlineData("SourceDir\\x\0")]
        [InlineData(null)]
        public void RelativePathIsRefused(string relativePath)
        {
            Assert.Throws<UnsafePathException>(() => PathContainment.CombineRelativePath(BaseDir, relativePath));
        }

        [Fact]
        public void NestedPathIsAllowedWithEitherSeparator()
        {
            var expected = Expected("SourceDir", "PFiles", "App");
            Assert.Equal(expected, PathContainment.CombineRelativePath(BaseDir, @"SourceDir\PFiles\App"));
            Assert.Equal(expected, PathContainment.CombineRelativePath(BaseDir, @"SourceDir/PFiles/App"));
            Assert.Equal(expected, PathContainment.CombineRelativePath(BaseDir, @"SourceDir\PFiles/App"));
            Assert.Equal(expected, PathContainment.CombineRelativePath(BaseDir, @"SourceDir\PFiles\App\"));
            Assert.Equal(expected, PathContainment.CombineRelativePath(BaseDir, @"SourceDir\\PFiles\.\App"));
        }

        [Fact]
        public void OrdinaryDirectoryNamesAreAllowed()
        {
            Assert.Equal(Expected("SourceDir", "Contoso Inc.", "~TestMSIWithExternalCab"), PathContainment.CombineRelativePath(BaseDir, @"SourceDir\Contoso Inc.\~TestMSIWithExternalCab"));
            Assert.Equal(Expected("SourceDir", "..data", "x.."), PathContainment.CombineRelativePath(BaseDir, @"SourceDir\..data\x.."));
        }

        [Theory]
        [InlineData(@"")]
        [InlineData(@".")]
        [InlineData(@".\")]
        public void EmptyRelativePathIsTheBaseDirectory(string relativePath)
        {
            Assert.Equal(BaseDir, PathContainment.CombineRelativePath(BaseDir, relativePath));
        }

        [Fact]
        public void NameThatBecomesTraversalInTheNativeCodePageIsRefused()
        {
            // Fullwidth "..\" that a best-fit conversion to an ANSI code page turns into "..\".
            var name = "\uff0e\uff0e\uff3cevil.exe";
            var encoding = FakeBestFitEncoding();
            Assert.Equal(@"..\evil.exe", encoding.GetString(encoding.GetBytes(name)));

            Assert.Equal(Expected(name), PathContainment.CombineFileName(BaseDir, name));
            Assert.Throws<UnsafePathException>(() => PathContainment.CombineFileName(BaseDir, name, encoding));
            Assert.Throws<UnsafePathException>(() => PathContainment.CombineRelativePath(BaseDir, @"SourceDir\" + name, encoding));
            Assert.Throws<UnsafePathException>(() => PathContainment.CombineFileName(BaseDir, "C\uff1a", encoding));
        }

        [Fact]
        public void NameThatConvertsHarmlesslyInTheNativeCodePageIsAllowedUnchanged()
        {
            var name = "\uff41\uff42\uff43.txt";
            var encoding = FakeBestFitEncoding();
            Assert.Equal(Expected(name), PathContainment.CombineFileName(BaseDir, name, encoding));
            Assert.Equal(Expected("SourceDir", name), PathContainment.CombineRelativePath(BaseDir, @"SourceDir\" + name, encoding));
        }

        private static Encoding FakeBestFitEncoding()
        {
            return Encoding.GetEncoding("us-ascii", new FullwidthBestFitFallback(), DecoderFallback.ReplacementFallback);
        }

        /// <summary>
        /// Maps fullwidth ASCII (U+FF01-U+FF5E) to ASCII the way Windows best-fit code page conversion does, and anything else to '?'.
        /// </summary>
        private sealed class FullwidthBestFitFallback : EncoderFallback
        {
            public override int MaxCharCount
            {
                get { return 1; }
            }

            public override EncoderFallbackBuffer CreateFallbackBuffer()
            {
                return new Buffer();
            }

            private sealed class Buffer : EncoderFallbackBuffer
            {
                private char _replacement;
                private bool _pending;

                public override bool Fallback(char charUnknown, int index)
                {
                    _replacement = charUnknown >= '\uff01' && charUnknown <= '\uff5e' ? (char)(charUnknown - 0xfee0) : '?';
                    _pending = true;
                    return true;
                }

                public override bool Fallback(char charUnknownHigh, char charUnknownLow, int index)
                {
                    _replacement = '?';
                    _pending = true;
                    return true;
                }

                public override char GetNextChar()
                {
                    if (!_pending)
                    {
                        return '\0';
                    }
                    _pending = false;
                    return _replacement;
                }

                public override bool MovePrevious()
                {
                    if (_pending)
                    {
                        return false;
                    }
                    _pending = true;
                    return true;
                }

                public override int Remaining
                {
                    get { return _pending ? 1 : 0; }
                }
            }
        }
    }
}
