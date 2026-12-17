using System;
using System.Collections.Generic;
using System.Linq;
using System.Text;

namespace LessMsi.Msi
{
    /// <summary>
    /// Builds output paths from names read out of a package (msi, msp or any OLE storage file) so the result can't leave the output directory.
    /// The checks work on the strings alone and behave the same on every platform: both '\' and '/' are separators.
    /// </summary>
    public static class PathContainment
    {
        private static readonly char[] Separators = { '\\', '/' };

        // Windows opens a device rather than a file for these names (in any directory and with any extension on older versions of Windows).
        // Windows Installer can't install a file or directory with one of these names, so no legitimate package uses them.
        private static readonly string[] ReservedDeviceNames =
        {
            "CON", "PRN", "AUX", "NUL", "CONIN$", "CONOUT$",
            "COM0", "COM1", "COM2", "COM3", "COM4", "COM5", "COM6", "COM7", "COM8", "COM9", "COM\u00b9", "COM\u00b2", "COM\u00b3",
            "LPT0", "LPT1", "LPT2", "LPT3", "LPT4", "LPT5", "LPT6", "LPT7", "LPT8", "LPT9", "LPT\u00b9", "LPT\u00b2", "LPT\u00b3"
        };

        /// <summary>
        /// Combines a trusted base directory with a relative directory path from a package.
        /// Empty and "." segments are dropped, so an empty path or "." returns the base directory.
        /// </summary>
        /// <exception cref="UnsafePathException">The path is rooted, has a drive letter, a '..' segment or anything else that could leave <paramref name="baseDirectory"/>.</exception>
        public static string CombineRelativePath(string baseDirectory, string relativePath)
        {
            return CombineRelativePath(baseDirectory, relativePath, null);
        }

        /// <param name="nativeEncoding">
        /// If not null, the path is also checked as it reads after conversion to this code page.
        /// Use it when the result goes to a native ANSI API: Windows best-fit conversion turns some characters into '\', '.' or ':'.
        /// </param>
        public static string CombineRelativePath(string baseDirectory, string relativePath, Encoding nativeEncoding)
        {
            if (string.IsNullOrEmpty(baseDirectory))
            {
                throw new ArgumentNullException("baseDirectory");
            }
            Check(relativePath, false, nativeEncoding);
            var segments = relativePath.Split(Separators).Where(segment => segment.Length > 0 && segment != ".");
            return Join(baseDirectory, segments);
        }

        /// <summary>
        /// Combines a trusted base directory with a single file name from a package.
        /// </summary>
        /// <exception cref="UnsafePathException">The name is empty, contains a separator or ':', is made only of dots and spaces or is a reserved device name.</exception>
        public static string CombineFileName(string baseDirectory, string fileName)
        {
            return CombineFileName(baseDirectory, fileName, null);
        }

        /// <param name="nativeEncoding">See <see cref="CombineRelativePath(string, string, Encoding)"/>.</param>
        public static string CombineFileName(string baseDirectory, string fileName, Encoding nativeEncoding)
        {
            if (string.IsNullOrEmpty(baseDirectory))
            {
                throw new ArgumentNullException("baseDirectory");
            }
            Check(fileName, true, nativeEncoding);
            return Join(baseDirectory, new[] { fileName });
        }

        private static void Check(string value, bool isFileName, Encoding nativeEncoding)
        {
            var reason = GetRefusalReason(value, isFileName);
            if (reason == null && nativeEncoding != null && value.Any(c => c > '\u007f'))
            {
                var converted = nativeEncoding.GetString(nativeEncoding.GetBytes(value));
                var convertedReason = GetRefusalReason(converted, isFileName);
                if (convertedReason != null)
                {
                    reason = string.Format("in the {0} code page it becomes \"{1}\" and {2}", nativeEncoding.WebName, EscapeControlCharacters(converted), convertedReason);
                }
            }
            if (reason != null)
            {
                throw new UnsafePathException(string.Format("Refused the {0} \"{1}\" from the package because {2}. Extracting it could write outside of the output directory.", isFileName ? "file name" : "path", EscapeControlCharacters(value), reason));
            }
        }

        // Names from a package end up on a console or in a dialog, so control characters (escape sequences included) are written out as \uXXXX.
        internal static string EscapeControlCharacters(string value)
        {
            if (value == null || !value.Any(c => c < ' '))
            {
                return value;
            }
            var result = new StringBuilder(value.Length + 8);
            foreach (var c in value)
            {
                if (c < ' ')
                {
                    result.AppendFormat("\\u{0:x4}", (int)c);
                }
                else
                {
                    result.Append(c);
                }
            }
            return result.ToString();
        }

        private static string GetRefusalReason(string value, bool isFileName)
        {
            if (value == null)
            {
                return "it is missing";
            }
            if (isFileName && value.Length == 0)
            {
                return "it is empty";
            }
            if (value.Length > 0 && Separators.Contains(value[0]))
            {
                return "it is rooted (it starts with a path separator, as UNC and \\\\?\\ paths do)";
            }
            if (value.IndexOf(':') >= 0)
            {
                return "it contains ':' (a drive letter or an NTFS alternate data stream)";
            }
            if (value.Any(c => c < ' '))
            {
                return "it contains a control character";
            }
            if (isFileName && value.IndexOfAny(Separators) >= 0)
            {
                return "it contains a path separator";
            }
            foreach (var segment in value.Split(Separators))
            {
                if (!isFileName && (segment.Length == 0 || segment == "."))
                {
                    continue;
                }
                // Windows drops trailing dots and spaces, so "..." or ".. " can end up meaning ".." or the directory itself.
                if (segment.TrimEnd('.', ' ').Length == 0)
                {
                    return "it has a '..' segment or a name made only of dots and spaces";
                }
                if (IsReservedDeviceName(segment))
                {
                    return string.Format("\"{0}\" is a reserved device name", segment);
                }
            }
            return null;
        }

        private static bool IsReservedDeviceName(string segment)
        {
            var dot = segment.IndexOf('.');
            var name = (dot >= 0 ? segment.Substring(0, dot) : segment).TrimEnd(' ');
            return ReservedDeviceNames.Any(device => string.Equals(device, name, StringComparison.OrdinalIgnoreCase));
        }

        private static string Join(string baseDirectory, IEnumerable<string> segments)
        {
            var result = new StringBuilder(baseDirectory);
            foreach (var segment in segments)
            {
                if (!Separators.Contains(result[result.Length - 1]))
                {
                    result.Append(System.IO.Path.DirectorySeparatorChar);
                }
                result.Append(segment);
            }
            return result.ToString();
        }
    }
}
