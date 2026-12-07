using LessIO;
using LessMsi.Msi;
using Microsoft.Tools.WindowsInstallerXml.Msi;
using Xunit;

namespace LessMsi.Tests
{
    /// <summary>
    /// Extracts copies of msi_with_external_cab.msi whose tables were changed to point outside of the output directory.
    /// </summary>
    public class PathTraversalTests : TestBase
    {
        private const string MsiFileName = "msi_with_external_cab.msi";
        private const string CabFileName = "msi_with_external_cab.cab";

        [Fact]
        public void RootedFileNameIsRefused()
        {
            var root = PrepareTestDir("RootedFileName");
            var escapedDir = Path.Combine(root, "escaped");
            FileSystem.CreateDirectory(escapedDir);
            var escapedFile = Path.Combine(escapedDir, "pwned.txt");
            var msi = CraftMsi(root, "UPDATE `File` SET `FileName` = '" + escapedFile.PathString + "'");

            Assert.Throws<UnsafePathException>(() => Wixtracts.ExtractFiles(msi, Path.Combine(root, "out", "extract").PathString));
            Assert.False(FileSystem.Exists(escapedFile), "A file was written outside of the output directory.");
        }

        [Fact]
        public void ParentDirectoryInDefaultDirIsRefused()
        {
            var root = PrepareTestDir("ParentDirectoryInDefaultDir");
            // The file goes to out\extract\SourceDir\PFiles\<DefaultDir>, so four '..' lead back to root.
            var msi = CraftMsi(root, @"UPDATE `Directory` SET `DefaultDir` = '..\..\..\..\escaped' WHERE `Directory` = 'INSTALLFOLDER'");

            Assert.Throws<UnsafePathException>(() => Wixtracts.ExtractFiles(msi, Path.Combine(root, "out", "extract").PathString));
            Assert.False(FileSystem.Exists(Path.Combine(root, "escaped")), "A directory was created outside of the output directory.");
        }

        [Fact]
        public void ParentDirectoryInCabinetNameIsRefused()
        {
            var root = PrepareTestDir("ParentDirectoryInCabinetName");
            // The msi is in in\sub, so the source cab resolves to in\escaped.cab and the local copy to out\escaped.cab.
            var msi = CraftMsi(root, @"UPDATE `Media` SET `Cabinet` = '..\escaped.cab'");
            FileSystem.Copy(GetMsiTestFile(CabFileName), Path.Combine(root, "in", "escaped.cab"));

            Assert.Throws<UnsafePathException>(() => Wixtracts.ExtractFiles(msi, Path.Combine(root, "out", "extract").PathString));
            Assert.False(FileSystem.Exists(Path.Combine(root, "out", "escaped.cab")), "A cab was copied outside of the output directory.");
        }

        [Fact]
        public void CommandLineOutputForRefusedNameHasNoControlCharacters()
        {
            var root = PrepareTestDir("ControlCharacterInFileName");
            var msi = CraftMsi(root, "UPDATE `File` SET `FileName` = 'evil\u001b[2J.txt'");

            string consoleOutput = null;
            Assert.Throws<ExitCodeException>(() => RunCommandLine(string.Format("x \"{0}\" \"{1}\\\\\"", msi.PathString, Path.Combine(root, "out", "extract").PathString), out consoleOutput));

            Assert.Contains("Refused the file name", consoleOutput);
            // The output is read line by line, so the only line breaks left in it are the ones the test adds.
            Assert.DoesNotContain(consoleOutput, c => c < ' ' && c != '\t' && c != '\r' && c != '\n');
        }

        private Path PrepareTestDir(string testName)
        {
            var root = GetTestOutputDir(Path.Empty, "PathTraversal_" + testName);
            if (FileSystem.Exists(root))
            {
                FileSystem.RemoveDirectory(root, true);
            }
            FileSystem.CreateDirectory(Path.Combine(root, "in", "sub"));
            FileSystem.CreateDirectory(Path.Combine(root, "out"));
            return root;
        }

        private Path CraftMsi(Path root, string updateQuery)
        {
            var msi = Path.Combine(root, "in", "sub", MsiFileName);
            FileSystem.Copy(GetMsiTestFile(MsiFileName), msi);
            FileSystem.Copy(GetMsiTestFile(CabFileName), Path.Combine(root, "in", "sub", CabFileName));
            FileSystem.SetAttributes(msi, FileAttributes.Normal);
            var db = new Database(msi.PathString, OpenDatabase.Transact);
            try
            {
                using (db.OpenExecuteView(updateQuery))
                {
                    // Executing the view applies the update; there is nothing to read from it.
                }
                db.Commit();
            }
            finally
            {
                db.Close();
            }
            return msi;
        }
    }
}
