// Permission is hereby granted, free of charge, to any person obtaining
// a copy of this software and associated documentation files (the
// "Software"), to deal in the Software without restriction, including
// without limitation the rights to use, copy, modify, merge, publish,
// distribute, sublicense, and/or sell copies of the Software, and to
// permit persons to whom the Software is furnished to do so, subject to
// the following conditions:
// 
// The above copyright notice and this permission notice shall be
// included in all copies or substantial portions of the Software.
// 
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
// EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
// MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND
// NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE
// LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION
// OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION
// WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
//
// Copyright (c) 2004 Scott Willeke (http://scott.willeke.com)
//
// Authors:
//	Scott Willeke (scott@willeke.com)
//
using System;
using System.Collections;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.IO.Packaging;
using System.Linq;
using System.Text;
using System.Threading;
using LessMsi.OleStorage;
using LibMSPackN;
using Microsoft.Tools.WindowsInstallerXml.Msi;
using LessIO;
using Path = LessIO.Path;

namespace LessMsi.Msi
{
    public class Wixtracts
    {
        #region class ExtractionProgress

        /// <summary>
        /// Provides progress information during an extraction operatation.
        /// </summary>
        public class ExtractionProgress : IAsyncResult
        {
            private string _currentFileName;
            private ExtractionActivity _activity;
            private readonly ManualResetEvent _waitSignal;
            private readonly AsyncCallback _callback;
            private readonly int _totalFileCount;
            private int _filesExtracted;

            public ExtractionProgress(AsyncCallback progressCallback, int totalFileCount)
            {
                _activity = ExtractionActivity.Initializing;
                _currentFileName = "";
                _callback = progressCallback;
                _waitSignal = new ManualResetEvent(false);
                _totalFileCount = totalFileCount;
                _filesExtracted = 0;
            }

            internal void ReportProgress(ExtractionActivity activity, string currentFileName, int filesExtractedSoFar)
            {
                lock (this)
                {
                    _activity = activity;
                    _currentFileName = currentFileName;
                    _filesExtracted = filesExtractedSoFar;

                    if (this.IsCompleted)
                        _waitSignal.Set();

                    if (_callback != null)
                        _callback(this);
                }
            }

            /// <summary>
            /// The total number of files to be extracted for this operation.
            /// </summary>
            public int TotalFileCount
            {
                get
                {
                    lock (this)
                    {
                        return _totalFileCount;
                    }
                }
            }

            /// <summary>
            /// The number of files extracted so far
            /// </summary>
            public int FilesExtractedSoFar
            {
                get
                {
                    lock (this)
                    {
                        return _filesExtracted;
                    }
                }
            }


            /// <summary>
            /// If <see cref="Activity"/> is <see cref="ExtractionActivity.ExtractingFile"/>, specifies the name of the file being extracted.
            /// </summary>
            public string CurrentFileName
            {
                get
                {
                    lock (this)
                    {
                        return _currentFileName;
                    }
                }
            }

            /// <summary>
            /// Specifies the current activity.
            /// </summary>
            public ExtractionActivity Activity
            {
                get
                {
                    lock (this)
                    {
                        return _activity;
                    }
                }
            }

            #region IAsyncResult Members

            object IAsyncResult.AsyncState
            {
                get
                {
                    lock (this)
                    {
                        return this;
                    }
                }
            }

            bool IAsyncResult.CompletedSynchronously
            {
                get
                {
                    lock (this)
                    {
                        return false;
                    }
                }
            }

            public WaitHandle AsyncWaitHandle
            {
                get
                {
                    lock (this)
                    {
                        return _waitSignal;
                    }
                }
            }

            public bool IsCompleted
            {
                get
                {
                    lock (this)
                    {
                        return this.Activity == ExtractionActivity.Complete;
                    }
                }
            }

            #endregion
        }

        #endregion

        #region enum ExtractionActivity

        /// <summary>
        /// Specifies the differernt available activities.
        /// </summary>
        public enum ExtractionActivity
        {
            Initializing,
            Uncompressing,
            ExtractingFile,
            Complete
        }

        #endregion

        public static void ExtractFiles(Path msi, string outputDir)
        {
            ExtractFiles(msi, outputDir, new string[0], null, ExtractionMode.Default);
        }

		public static void ExtractFiles(Path msi, string outputDir, string[] fileNamesToExtract)
		{
			var msiFiles = GetMsiFileFromFileNames(msi, fileNamesToExtract);
			ExtractFiles(msi, outputDir, msiFiles, null, ExtractionMode.Default);
		}

        public static void ExtractFiles(Path msi, string outputDir, string[] fileNamesToExtract, AsyncCallback progressCallback, ExtractionMode extractionMode)
        {
            var msiFiles = GetMsiFileFromFileNames(msi, fileNamesToExtract);
            ExtractFiles(msi, outputDir, msiFiles, progressCallback, extractionMode);
        }

        private static MsiFile[] GetMsiFileFromFileNames(Path msi, string[] fileNamesToExtract)
	    {
		    var msiFiles = MsiFile.CreateMsiFilesFromMSI(msi);
			Array.Sort(msiFiles, (f1, f2) => string.Compare(f1.LongFileName, f2.LongFileName, StringComparison.InvariantCulture));

		    var fileNamesToExtractAsMsiFiles = new List<MsiFile>();
		    foreach (var fileName in fileNamesToExtract)
		    {
			    var found = Array.BinarySearch(msiFiles, fileName, FileNameComparer.Default);
			    if (found >= 0)
					fileNamesToExtractAsMsiFiles.Add(msiFiles[found]);
				else
				    Console.WriteLine("File {0} was not found in the msi.", fileName);
		    }
		    return fileNamesToExtractAsMsiFiles.ToArray();
	    }

	    private sealed class FileNameComparer : IComparer
	    {
		    static readonly FileNameComparer _default = new FileNameComparer();
			
			public static FileNameComparer Default
		    {
				get { return _default; }
		    }

		    int IComparer.Compare(object x, object y)
		    {
				//expect two MsiFile or one MsiFile and one string:
			    var getName = new Func<object, string>((object fileOrName) => fileOrName is MsiFile ? ((MsiFile) fileOrName).LongFileName : (string)fileOrName);
			    var xName = getName(x);
			    var yName = getName(y);
				return string.Compare(xName, yName, StringComparison.InvariantCulture);
		    }
	    }

        /// <summary>
        /// Extracts the compressed files from the specified MSI file to the specified output directory.
        /// If specified, the list of <paramref name="filesToExtract"/> objects are the only files extracted.
        /// </summary>
        /// <param name="filesToExtract">The files to extract or null or empty to extract all files.</param>
        /// <param name="progressCallback">Will be called during during the operation with progress information, and upon completion. The argument will be of type <see cref="ExtractionProgress"/>.</param>
        /// <param name="extractionMode">Enum value for files extraction without folder structure</param>
        public static void ExtractFiles(
			Path msi,
			string outputDir,
			MsiFile[] filesToExtract,
			AsyncCallback progressCallback,
			ExtractionMode extractionMode)
        {
            if (msi.IsEmpty)
                throw new ArgumentNullException("msi");
            if (string.IsNullOrEmpty(outputDir))
                throw new ArgumentNullException("outputDir");

            int filesExtractedSoFar = 0;
			//Refrence on Embedding files: https://msdn.microsoft.com/en-us/library/aa369279.aspx
            ExtractionProgress progress = null;
            Database msidb = new Database(msi.PathString, OpenDatabase.ReadOnly);
	        try
	        {
		        var extractAllFiles = filesToExtract == null || filesToExtract.Length < 1;
		        if (extractAllFiles)
			        filesToExtract = MsiFile.CreateMsiFilesFromMSI(msidb);

		        // if the msi has no File table rows at all we're going to extract the Binary table instead, so count those for progress reporting.
		        progress = new ExtractionProgress(progressCallback, extractAllFiles && filesToExtract.Length == 0 ? CountBinaryStreams(msidb) : filesToExtract.Length);

		        if (!FileSystem.Exists(msi))
		        {
			        Trace.WriteLine("File \'" + msi + "\' not found.");
			        progress.ReportProgress(ExtractionActivity.Complete, "", filesExtractedSoFar);
			        return;
		        }

		        progress.ReportProgress(ExtractionActivity.Initializing, "", filesExtractedSoFar);
                var outputDirPath = new Path(outputDir);
                if (!FileSystem.Exists(outputDirPath)) 
				{
		            FileSystem.CreateDirectory(outputDirPath);
				}

		        //map short file names to the msi file entry
		        var fileEntryMap = new Dictionary<string, MsiFile>(filesToExtract.Length, StringComparer.InvariantCulture);
		        foreach (var fileEntry in filesToExtract)
		        {
			        MsiFile existingFile = null;
			        if (fileEntryMap.TryGetValue(fileEntry.File, out existingFile))
			        {	//NOTE: This used to be triggered when we ignored case of file, but now we don't ignore case so this is unlikely to occur.
						// Differing only by case is not compliant with the msi specification but some installers do it (e.g. python, see issue 28).
				        Debug.Print("!!Found duplicate file using key {0}. The existing key was {1}", fileEntry.File, existingFile.File);
			        }
			        else
			        {
				        fileEntryMap.Add(fileEntry.File, fileEntry);
			        }
		        }

		        Debug.Assert(fileEntryMap.Count == filesToExtract.Length, "Duplicate files must have caused some files to not be in the map.");

		        var cabInfos = CabsFromMsiToDisk(msi, msidb, outputDir);
		        var cabDecompressors = MergeCabs(cabInfos);
		        try
		        {
			        foreach (MSCabinet decompressor in cabDecompressors)
			        {
				        foreach (var compressedFile in decompressor.GetFiles())
				        {
					        // if the user didn't select this in the UI for extraction, skip it.
					        if (!fileEntryMap.ContainsKey(compressedFile.Filename))
						        continue;
					        var entry = fileEntryMap[compressedFile.Filename];
					        progress.ReportProgress(ExtractionActivity.ExtractingFile, entry.LongFileName, filesExtractedSoFar);
					        string targetDirectoryForFile = GetTargetDirectory(outputDir, entry.Directory);
                            // libmspack gets the destination as an ANSI string, so names are also checked as they read in the ANSI code page.
                            LessIO.Path destName = new LessIO.Path(PathContainment.CombineFileName(targetDirectoryForFile, entry.LongFileName, Encoding.Default));
					        if (IsExtractionModeAllowsDuplicates(extractionMode) && FileSystem.Exists(destName))
					        {
						        Debug.Fail(string.Format("output file '{0}' already exists. We'll make it unique, but this is probably a strange msi or a bug in this program.", destName));

						        //make unique
						        // ReSharper disable HeuristicUnreachableCode
						        Trace.WriteLine(string.Concat("Duplicate file found \'", destName, "\'"));
						        int duplicateCount = 0;
						        Path uniqueName;
						        do
						        {
							        uniqueName = new Path(destName + "." + "duplicate" + ++duplicateCount);
						        } while (FileSystem.Exists(uniqueName));
						        destName = uniqueName;
						        // ReSharper restore HeuristicUnreachableCode
					        }
					        Trace.WriteLine(string.Concat("Extracting File \'", compressedFile.Filename, "\' to \'", destName, "\'"));
					        compressedFile.ExtractTo(destName.PathString);
					        filesExtractedSoFar++;
				        }
			        }
		        }
		        finally
		        {	//cleanup the decompressors allocated in MergeCabs
			        foreach (var decomp in cabDecompressors)
			        {
				        decomp.Close(false);
			        }
                    // also delete any cabs we copied:
                    foreach (var cabInf in cabInfos)
                    {
                        if (cabInf.DoesNeedDeleted)
                        {
                            DeleteFileForcefully(new Path(cabInf.LocalCabFile));
                        }
                    }
                }

                /* Some msi files are what we call "stub" or "wrapper" msi files: they have no rows in the
                 * File table at all and instead keep their real payload in the Binary table, which they run
                 * with a custom action (e.g. Thunderbird's setup.msi). For those the loop above extracts
                 * nothing at all, so fall back to writing the Binary table streams out instead of silently
                 * producing an empty output directory.
                 */
                if (extractAllFiles && filesExtractedSoFar == 0)
                    filesExtractedSoFar = ExtractBinaryStreams(msidb, outputDir, progress, filesExtractedSoFar);
	        }
	        finally
	        {
		        if (msidb != null)
			        msidb.Close();
		        if (progress != null)
			        progress.ReportProgress(ExtractionActivity.Complete, "", filesExtractedSoFar);
	        }
        }
        /// <summary>
        /// The name of the subdirectory of the output directory that binary table streams are extracted to.
        /// </summary>
        public const string BinaryOutputDirectoryName = "_Binary";

        /// <summary>
        /// Extracts the streams stored in the Binary table to the <see cref="BinaryOutputDirectoryName"/> 
        /// subdirectory of <paramref name="outputDir"/>. Used for msi files that carry their payload in the 
        /// Binary table rather than in the File table.
        /// </summary>
        /// <returns>The number of files extracted so far, including the binary streams extracted here.</returns>
        private static int ExtractBinaryStreams(Database msidb, string outputDir, ExtractionProgress progress, int filesExtractedSoFar)
        {
            if (!msidb.TableExists("Binary"))
                return filesExtractedSoFar;

            var binaryOutputDir = LessIO.Path.Combine(outputDir, BinaryOutputDirectoryName);
            using (var view = msidb.OpenView("SELECT `Name`, `Data` FROM `Binary`"))
            {
                view.Execute();
                Record sourceRecord;
                while (view.Fetch(out sourceRecord))
                {
                    using (sourceRecord)
                    {
                        var streamName = sourceRecord.GetString(1);
                        if (string.IsNullOrEmpty(streamName))
                            continue;

                        streamName = MakeValidFileName(streamName);
                        progress.ReportProgress(ExtractionActivity.ExtractingFile, streamName, filesExtractedSoFar);

                        if (!FileSystem.Exists(binaryOutputDir))
                            FileSystem.CreateDirectory(binaryOutputDir);

                        var destName = LessIO.Path.Combine(binaryOutputDir, streamName);
                        Trace.WriteLine(string.Concat("Extracting Binary table stream \'", streamName, "\' to \'", destName, "\'"));

                        var buffer = new byte[80 * 1024];
                        using (var target = new FileStream(destName.PathString, FileMode.Create, FileAccess.Write, FileShare.None))
                        {
                            int bytesRead;
                            while ((bytesRead = sourceRecord.GetStream(2, buffer, buffer.Length)) > 0)
                                target.Write(buffer, 0, bytesRead);
                        }
                        filesExtractedSoFar++;
                    }
                }
            }
            return filesExtractedSoFar;
        }

        /// <summary>
        /// Replaces characters that are not valid in a file name so a stream name can be used as a file name.
        /// </summary>
        private static string MakeValidFileName(string fileName)
        {
            foreach (var invalidChar in System.IO.Path.GetInvalidFileNameChars())
                fileName = fileName.Replace(invalidChar, '_');
            return fileName;
        }

        /// <summary>
        /// Checks if given extraction mode value allows duplicate files during extraction
        /// </summary>
        /// <param name="extractionMode"></param>
        /// <returns>Boolean flag for using duplicate files</returns>
        private static bool IsExtractionModeAllowsDuplicates(ExtractionMode extractionMode)
		{
			bool duplicateFilesFlag = extractionMode != ExtractionMode.OverwriteExtraction;

			return duplicateFilesFlag;
		}

        /// <summary>
        /// Returns the number of streams in the Binary table of the specified database, or zero if there is no such table.
        /// </summary>
        private static int CountBinaryStreams(Database msidb)
        {
            if (!msidb.TableExists("Binary"))
                return 0;

            var count = 0;
            using (var view = msidb.OpenView("SELECT `Name` FROM `Binary`"))
            {
                view.Execute();
                Record sourceRecord;
                while (view.Fetch(out sourceRecord))
                {
                    using (sourceRecord)
                        count++;
                }
            }
            return count;
        }

        /// <summary>
        /// Returns true if the specified cab file declares at least one folder. Cabs that declare no folders at all
        /// are skipped, because the native cab reader cannot open them.
        /// </summary>
        private static bool CabContainsFolders(string cabFilePath)
        {
            const int MinimumCabHeaderSize = 36;
            const int FolderCountOffset = 26;
            const ushort NoFolders = 0;

            try
            {
                using (var cabFile = new FileStream(cabFilePath, FileMode.Open, FileAccess.Read, FileShare.Read))
                {
                    var header = new byte[MinimumCabHeaderSize];
                    var headerBytesRead = cabFile.Read(header, 0, header.Length);
                    if (headerBytesRead < MinimumCabHeaderSize)
                        return false;
                    if (header[0] != (byte)'M' || header[1] != (byte)'S' || header[2] != (byte)'C' || header[3] != (byte)'F')
                        return false;

                    var folderCount = (ushort)(header[FolderCountOffset] | (header[FolderCountOffset + 1] << 8));
                    return folderCount != NoFolders;
                }
            }
            catch (IOException)
            {
                // let the cab reader itself report problems reading the file.
                return true;
            }
        }

        /// <summary>
        /// Deletes a file even if it is readonly.
        /// </summary>
        private static void DeleteFileForcefully(Path localFilePath)
	    {
            // In github issue #4 found that the cab files in the Win7SDK have the readonly attribute set and File.Delete fails to delete them. Explicitly unsetting that bit before deleting works okay...
            FileSystem.RemoveFile(localFilePath, true);
	    }

	    /// <summary>
		/// Allocates a decompressor for each cab and merges any cabs that need merged.
		/// </summary>
		/// <param name="cabinets"></param>
		/// <returns></returns>
	    private static IEnumerable<MSCabinet> MergeCabs(IList<CabInfo> cabInfos)
	    {
			/* Sometimes cab files are part of a set. We must merge those into their set before we leave here. 
			 * Otherwise extracting a file that extends beyond the bounds of one cab in the set will fail. This happens in VBRuntime.msi
			 * 
			 * It can be determined if a cabinet has further parts to load by examining the mscabd_cabinet::flags field:
			 * if (flags & MSCAB_HDR_PREVCAB) is non-zero, there is a predecessor cabinet to open() and prepend(). Its MS-DOS case-insensitive filename is mscabd_cabinet::prevname
			 * if (flags & MSCAB_HDR_NEXTCAB) is non-zero, there is a successor cabinet to open() and append(). Its MS-DOS case-insensitive filename is mscabd_cabinet::nextname
			 */
			var decompressors = new List<MSCabinet>();
			for (int i=0; i < cabInfos.Count; i++)
			{
				CabInfo cab = cabInfos[i];
                MSCabinet msCab = null;

                // A cab with no folders at all (e.g. the empty "#setup.cab" of a stub/wrapper msi) only makes
                // the native cab reader report an error, so skip it before handing it over.
                if (!CabContainsFolders(cab.LocalCabFile))
                {
                    Trace.WriteLine(string.Format("Cab \"{0}\" contains no folders. Skipping it.", cab.CabSourceName));
                    continue;
                }

                try
                {
                    msCab = new MSCabinet(cab.LocalCabFile); // NOTE: Deliberately not disposing. Caller must cleanup.
                }
                catch (Exception)
                {
                    // As seen in https://github.com/activescott/lessmsi/issues/104, sometimes bogus cabs are inside of a msi but they're not needed to extract any files from. So we should attempt to ignore this failure here:
                    Debug.Fail(
                        string.Format("Cab name \"{0}\" could not be read by cab reader. Will attempt to ignore...", cab.CabSourceName)
                    );
                    continue;
                }

                if ((msCab.Flags & MSCabinetFlags.MSCAB_HDR_NEXTCAB) != 0)
				{
					Debug.Assert(!string.IsNullOrEmpty(msCab.NextName), "Header indcates next cab but new cab not found.");
					// load the cab found in NextName:
					// Append it to msCab
					Debug.Print("Found cabinet set. Nextname: " + msCab.NextName);
					var nextCab = FindCabAndRemoveFromList(cabInfos, msCab.NextName);
					var msCabNext = new MSCabinet(nextCab.LocalCabFile);
					msCab.Append(msCabNext);
					decompressors.Add(msCab);
				}
				else if ((msCab.Flags & MSCabinetFlags.MSCAB_HDR_PREVCAB) != 0)
				{
					Debug.Assert(!string.IsNullOrEmpty(msCab.PrevName), "Header indcates prev cab but new cab not found.");
					Debug.Print("Found cabinet set. PrevName: " + msCab.PrevName);
					var prevCabInfo = FindCabAndRemoveFromList(cabInfos, msCab.PrevName);
					var msCabPrev = new MSCabinet(prevCabInfo.LocalCabFile);
					msCabPrev.Append(msCab);
					decompressors.Add(msCabPrev);
				}
				else
				{	// just a simple standalone cab
					decompressors.Add(msCab);
				}
			}
			return decompressors;
	    }

	    private static CabInfo FindCabAndRemoveFromList(IList<CabInfo> cabInfos, string soughtName)
	    {
		    for (var i = 0; i < cabInfos.Count; i++)
		    {
				if (string.Equals(cabInfos[i].CabSourceName, soughtName, StringComparison.InvariantCultureIgnoreCase))
				{
					var found = cabInfos[i];
					cabInfos.RemoveAt(i);
					return found;
				}
		    }
		    throw new Exception("Specified cab not found!");
	    }

	    private static string GetTargetDirectory(string rootDirectory, MsiDirectory relativePath)
        {
            LessIO.Path fullPath = new LessIO.Path(PathContainment.CombineRelativePath(rootDirectory, relativePath.GetPath(), Encoding.Default));
            if (!FileSystem.Exists(fullPath))
            {
                FileSystem.CreateDirectory(fullPath);
            }
            return fullPath.PathString;
        }
		

		/// <summary>
		/// Extracts cab files from the specified MSIDB and puts them in the specified outputdir.
		/// </summary>
		/// <param name="msidb"></param>
		/// <param name="outputDir"></param>
		/// <returns></returns>
	    private static List<CabInfo> CabsFromMsiToDisk(Path msi, Database msidb, string outputDir)
	    {
		    const string query = "SELECT * FROM `Media`";
		    var localCabFiles = new List<CabInfo>();
		    View mediaView;
		    try
		    {
			    mediaView = msidb.OpenExecuteView(query);
		    }
		    catch (Exception eNoMediaTable)
		    {
			    // Merge modules (.msm) have no Media table at all: their cabinet always lives in the _Streams table.
			    Trace.WriteLine(string.Format("Could not read the Media table ({0}). Looking for cabinets in the package streams instead.", eNoMediaTable.Message));
			    mediaView = null;
		    }

		    using (mediaView)
		    {
			    if (mediaView == null)
				    return CabsFromPackageStreams(msi, msidb, outputDir);

			    Record record;
                while (mediaView.Fetch(out record))
                {
					using (record)
					{
						const int MsiInterop_Media_Cabinet = 4;
						string cabSourceName = record[MsiInterop_Media_Cabinet];
						if (string.IsNullOrEmpty(cabSourceName))
						{
							Debug.Print("Empty Cabinet value in Media table. This happens, but it's rare and it's weird!");
								//Debug.Fail("Couldn't find media CAB file inside the MSI (bad media table?)."); 
							continue;
						}
						if (!string.IsNullOrEmpty(cabSourceName))
						{
							bool extract = false;
                            bool doDeleteLater = true;
                            // NOTE: If the cabinet name is preceded by the number sign, the cabinet is stored as a data stream inside the package. https://docs.microsoft.com/en-us/windows/win32/msi/cabinet
                            if (cabSourceName.StartsWith("#"))
							{
								extract = true;
								cabSourceName = cabSourceName.Substring(1);
							}
							// Checked before anything is written, copied or later deleted at this path. It also makes cabSourceName safe to use for originalCabFile below.
							Path localCabFile = new Path(PathContainment.CombineFileName(outputDir, cabSourceName, Encoding.Default));
							if (extract)
							{
								// extract cabinet, then explode all of the files to a temp directory
								ExtractCabFromPackage(localCabFile, cabSourceName, msidb, msi);
							}
							else
							{
								Path originalCabFile = Path.Combine(msi.Parent, cabSourceName);
                                if (!originalCabFile.Exists)
                                {
                                    throw ExternalCabNotFoundException.CreateFromCabPath(cabSourceName, msi.Parent.FullPathString);
                                }
                                // In cases like https://github.com/activescott/lessmsi/issues/169 the cab file was originally an embedded cab but the user extracted the cab into the same directory as the MSI manually, so it may already be there
                                if (!originalCabFile.Equals(localCabFile)) {
                                    FileSystem.Copy(originalCabFile, localCabFile);
                                } else {
                                    doDeleteLater = false;
                                }
							}
							/* http://code.google.com/p/lessmsi/issues/detail?id=1
								* apparently in some cases a file spans multiple CABs (VBRuntime.msi) so due to that we have get all CAB files out of the MSI and then begin extraction. Then after we extract everything out of all CAbs we need to release the CAB extractors and delete temp files.
								* Thanks to Christopher Hamburg for explaining this!
							*/
							var c = new CabInfo(localCabFile.PathString, cabSourceName, doDeleteLater);
							localCabFiles.Add(c);
						}
					}
                }
		    }

		    // A Media table that exists but names no cab is just as useless as no Media table at all.
		    if (localCabFiles.Count == 0)
			    localCabFiles.AddRange(CabsFromPackageStreams(msi, msidb, outputDir));

			return localCabFiles;
	    }

	    /// <summary>
	    /// Finds the cabinet of a package that has no usable Media table (merge modules, most notably) and
	    /// writes it to the output directory. The Windows Installer specification requires the cabinet of a
	    /// merge module to be stored in the _Streams table under the name "MergeModule.CABinet", so that
	    /// name is preferred; streams with a .cab extension are accepted too.
	    /// </summary>
	    private static List<CabInfo> CabsFromPackageStreams(Path msi, Database msidb, string outputDir)
	    {
		    const string mergeModuleCabinetName = "MergeModule.CABinet";
		    var cabStreamNames = new List<string>();
		    try
		    {
			    using (var view = msidb.OpenExecuteView("SELECT `Name` FROM `_Streams`"))
			    {
				    Record record;
				    while (view.Fetch(out record))
				    {
					    using (record)
					    {
						    var streamName = record.GetString(1);
						    if (string.IsNullOrEmpty(streamName))
							    continue;
						    if (string.Equals(streamName, mergeModuleCabinetName, StringComparison.InvariantCultureIgnoreCase)
						        || streamName.EndsWith(".cab", StringComparison.InvariantCultureIgnoreCase))
							    cabStreamNames.Add(streamName);
					    }
				    }
			    }
		    }
		    catch (Exception eNoStreamsTable)
		    {
			    Trace.WriteLine(string.Format("Could not read the _Streams table ({0}).", eNoStreamsTable.Message));
		    }

		    var cabFiles = new List<CabInfo>(cabStreamNames.Count);
		    foreach (var cabStreamName in cabStreamNames)
		    {
			    Path localCabFile = Path.Combine(outputDir, cabStreamName);
			    Trace.WriteLine(string.Format("Extracting cabinet '{0}' from the package streams.", cabStreamName));
			    ExtractCabFromPackage(localCabFile, cabStreamName, msidb, msi);
			    cabFiles.Add(new CabInfo(localCabFile.PathString, cabStreamName, true));
		    }
		    return cabFiles;
	    }

	    class CabInfo
		{
			/// <summary>
			/// Name of the cab in the MSI.
			/// </summary>
			public string CabSourceName { get; set; }
            /// <summary>
			/// True if the cab needs deleted later.
			/// </summary>
			public bool DoesNeedDeleted { get; }
            /// <summary>
            /// Path of the CAB on local disk after we pop it out of the msi.
            /// </summary>
            public string LocalCabFile { get; set; } //TODO: Make LocalCabFile use LessIO.Path

			public CabInfo(string localCabFile, string cabSourceName, bool doesNeedDeleted)
			{
				LocalCabFile = localCabFile;
				CabSourceName = cabSourceName;
                DoesNeedDeleted = doesNeedDeleted;
			}
		}

		public static void ExtractCabFromPackage(Path destCabPath, string cabName, Database inputDatabase, LessIO.Path msiPath)
		{
			//NOTE: checking inputDatabase.TableExists("_Streams") here is not accurate. It reports that it doesn't exist at times when it is perfectly queryable. So we actually try it and look for a specific exception:
			//NOTE: we do want to tryStreams. It is more reliable when available and AFAICT it always /should/ be there according to the docs but isn't.
			const bool tryStreams = true;
			if (tryStreams)
			{
				try
				{
					ExtractCabFromPackageTraditionalWay(destCabPath, cabName, inputDatabase);
					// as long as TraditionalWay didn't throw, we'll leave it at that...
					return;
				}
				catch (Exception e)
				{
					Debug.WriteLine("ExtractCabFromPackageTraditionalWay Exception: {0}", e);
					// According to issue #78 (https://github.com/activescott/lessmsi/issues/78), WIX installers sometimes (always?)
					// don't have _Streams table yet they still install. Since it appears that msi files generally (BUT NOT ALWAYS - see X86 Debuggers And Tools-x86_en-us.msi) will have only one cab file, we'll try to just find it in the sterams and use it instead:
					Trace.WriteLine("MSI File has no _Streams table. Attempting alternate cab file extraction process...");
				}
			}

			using (var stg = new OleStorageFile(msiPath))
			{
				// MSIs do exist with >1. If we use the ExtractCabFromPackageTraditionalWay (via _Streams table) then it handles that. If we are using this fallback approach, multiple cabs is a bad sign!
				Debug.Assert(CountCabs(stg) == 1, string.Format("Expected 1 cab, but found {0}.", CountCabs(stg)));
				foreach (var strm in stg.GetStreams())
				{
					using (var bits = strm.GetStream(FileMode.Open, FileAccess.Read))
					{
						if (OleStorageFile.IsCabStream(bits))
						{
							Trace.WriteLine(String.Format("Found CAB bits in stream. Assuming it is for cab {0}.", destCabPath));
							Func<byte[], int> streamReader = destBuffer => bits.Read(destBuffer, 0, destBuffer.Length);
							CopyStreamToFile(streamReader, destCabPath);
						}
					}
				}
			}
		}

		private static int CountCabs(OleStorageFile stg)
		{
			return stg.GetStreams().Count(strm => OleStorageFile.IsCabStream((StreamInfo) strm));
		}

	    /// <summary>
	    /// Write the Cab to disk.
	    /// </summary>
	    /// <param name="destCabPath">Specifies the path to the file to contain the stream.</param>
	    /// <param name="cabName">Specifies the name of the file in the stream.</param>
	    /// <param name="inputDatabase">The MSI database to get cabs from.</param>
	    public static void ExtractCabFromPackageTraditionalWay(Path destCabPath, string cabName, Database inputDatabase)
        {
            using (View view = inputDatabase.OpenExecuteView(String.Concat("SELECT * FROM `_Streams` WHERE `Name` = '", cabName, "'")))
            {
                Record record;
                if (view.Fetch(out record))
                {
					using (record)
					{
						Func<byte[], int> streamReader = destBuffer =>
						{
							const int msiInteropStoragesData = 2; //From wiX:Index to column name Data into Record for row in Msi Table Storages
							var bytesWritten = record.GetStream(msiInteropStoragesData, destBuffer, destBuffer.Length);
							return bytesWritten;
						};
						CopyStreamToFile(streamReader, destCabPath);
					}
                }
            }
        }

		/// <summary>
		/// Copies the Stream of bytes from the specified streamReader to the specified destination path.
		/// </summary>
		/// <param name="streamReader">
		/// A callback like this:
		/// int StreamReader(byte[] destBuffer)
		/// The function should put bytes into the destBuffer and return the number of bytes written to the buffer.
		/// </param>
		/// <param name="destFile">The file to write the sreamReader's bits to.</param>
		private static void CopyStreamToFile(Func<byte[], int> streamReader, Path destFile)
		{
			using (var writer = new BinaryWriter(FileSystem.CreateFile(destFile)))
			{
				var buf = new byte[1024 * 1024];
				int bytesWritten;
				do
				{
					bytesWritten = streamReader(buf);
					if (bytesWritten > 0)
						writer.Write(buf, 0, bytesWritten);
				} while (bytesWritten > 0);
			}
		}
    }
}