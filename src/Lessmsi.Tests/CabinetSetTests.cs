using System;
using System.Collections.Generic;
using System.IO;
using LessMsi.Msi;
using Xunit;
using Path = LessIO.Path;

namespace LessMsi.Tests
{
    /// <summary>
    /// VBRuntime.msi stores its files in a cabinet set (Disk1.CAB continues into Disk2.CAB), which extraction merges into one cabinet.
    /// </summary>
    public class CabinetSetTests : TestBase
    {
        private const string MsiFileName = "VBRuntime.msi";

        // File table sizes. OLEPRO32.DLL is left out: it has never extracted from this MSI (see the skipped MiscTests.VBRuntime).
        // MSVBVM60.DLL starts in Disk1.CAB and ends in Disk2.CAB.
        private static readonly Dictionary<string, long> ExpectedSizes = new Dictionary<string, long>
        {
            { "REGTLIB.EXE", 30720 },
            { "ASYCFILT.DLL", 147728 },
            { "OLEAUT32.DLL", 598288 },
            { "VB6STKIT.DLL", 101888 },
            { "COMCAT.DLL", 22288 },
            { "MSVCRT40.DLL", 326656 },
            { "MSCOMCTL.OCX", 1066176 },
            { "STDOLE2.TLB", 17920 },
            { "MSVBVM60.DLL", 1388544 },
        };

        [Fact]
        public void CabinetSetExtractsWhenGarbageCollectedDuringExtraction()
        {
            var outputDir = GetTestOutputDir(Path.Empty, "CabinetSet_GarbageCollected").PathString;
            if (Directory.Exists(outputDir))
            {
                Directory.Delete(outputDir, true);
            }
            Directory.CreateDirectory(outputDir);

            // Collecting on every progress report runs any finalizer that is due while files are still being extracted.
            Wixtracts.ExtractFiles(GetMsiTestFile(MsiFileName), outputDir, new List<string>(ExpectedSizes.Keys).ToArray(), result =>
            {
#pragma warning disable S1215 // forcing a collection is what this test exercises
                GC.Collect();
#pragma warning restore S1215
                GC.WaitForPendingFinalizers();
            }, ExtractionMode.Default);

            foreach (var expected in ExpectedSizes)
            {
                var found = Directory.GetFiles(outputDir, expected.Key, SearchOption.AllDirectories);
                Assert.Equal(1, found.Length);
                Assert.Equal(expected.Value, new FileInfo(found[0]).Length);
            }
        }
    }
}
