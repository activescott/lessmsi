using System;
using System.Threading;
using LessIO;
using LessMsi.Gui;
using LessMsi.Gui.Model;
using LessMsi.Gui.Resources.Languages;
using LessMsi.Msi;
using Microsoft.Tools.WindowsInstallerXml.Msi;
using Xunit;

namespace LessMsi.Tests
{
    /// <summary>
    /// Opens a copy of msi_with_external_cab.msi whose Directory table has a parent cycle (ProgramFilesFolder and INSTALLFOLDER are each other's parent).
    /// </summary>
    public class DirectoryCycleTests : TestBase
    {
        private const string MsiFileName = "msi_with_external_cab.msi";
        private const string CabFileName = "msi_with_external_cab.cab";
        private static readonly TimeSpan HangTimeout = TimeSpan.FromSeconds(5);

        [Fact]
        public void ExtractionFailsOnDirectoryCycle()
        {
            var root = PrepareTestDir("Extraction");
            var msi = CraftCyclicMsi(root);

            var error = RunWithTimeout(() => Wixtracts.ExtractFiles(msi, Path.Combine(root, "out").PathString));

            Assert.IsType<System.IO.InvalidDataException>(error);
        }

        [Fact]
        public void ListingFailsOnDirectoryCycle()
        {
            var root = PrepareTestDir("Listing");
            var msi = CraftCyclicMsi(root);

            // The same steps MainFormPresenter takes to fill the file grid.
            var error = RunWithTimeout(() =>
            {
                foreach (var file in MsiFile.CreateMsiFilesFromMSI(msi))
                {
                    Assert.NotNull(new MsiFileItemView(file).Directory);
                }
            });

            Assert.IsType<System.IO.InvalidDataException>(error);
        }

        [Fact]
        public void GuiStatusBarShowsErrorOnDirectoryCycle()
        {
            var root = PrepareTestDir("Gui");
            var msi = CraftCyclicMsi(root);

            using (var form = new MainForm(msi.PathString))
            {
                Assert.StartsWith(Strings.ERROR, form.statusPanelDefault.Text);
                Assert.Contains("is its own ancestor", form.statusPanelDefault.Text);
            }
        }

        private static Exception RunWithTimeout(Action action)
        {
            Exception error = null;
            var thread = new Thread(() =>
            {
                try
                {
                    action();
                }
                catch (ThreadAbortException)
                {
                    // Raised by the Abort below when the action hangs.
                }
                catch (Exception e)
                {
                    error = e;
                }
            });
            thread.IsBackground = true;
            thread.Start();
            if (!thread.Join(HangTimeout))
            {
                thread.Abort();
                Assert.True(false, "Did not finish within " + HangTimeout.TotalSeconds + " seconds.");
            }
            Assert.NotNull(error);
            return error;
        }

        private Path PrepareTestDir(string testName)
        {
            var root = GetTestOutputDir(Path.Empty, "DirectoryCycle_" + testName);
            if (FileSystem.Exists(root))
            {
                FileSystem.RemoveDirectory(root, true);
            }
            FileSystem.CreateDirectory(Path.Combine(root, "out"));
            return root;
        }

        private Path CraftCyclicMsi(Path root)
        {
            var msi = Path.Combine(root, MsiFileName);
            FileSystem.Copy(GetMsiTestFile(MsiFileName), msi);
            FileSystem.Copy(GetMsiTestFile(CabFileName), Path.Combine(root, CabFileName));
            FileSystem.SetAttributes(msi, FileAttributes.Normal);
            var db = new Database(msi.PathString, OpenDatabase.Transact);
            try
            {
                using (db.OpenExecuteView("UPDATE `Directory` SET `Directory_Parent` = 'INSTALLFOLDER' WHERE `Directory` = 'ProgramFilesFolder'"))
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
