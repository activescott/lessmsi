using System;

namespace LessMsi.Msi
{
    /// <summary>
    /// Thrown when a name read from a package (e.g. a file name, directory name or cabinet name in an msi) would put an output file or directory outside of the output directory.
    /// </summary>
    public class UnsafePathException : Exception
    {
        public UnsafePathException()
        {
        }

        public UnsafePathException(string message)
            : base(message)
        {
        }

        public UnsafePathException(string message, Exception inner)
            : base(message, inner)
        {
        }
    }
}
