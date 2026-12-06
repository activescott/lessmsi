using System.Text;

namespace LessMsi.Msi
{
    public static class PathContainment
    {
        public static string CombineRelativePath(string baseDirectory, string relativePath)
        {
            return CombineRelativePath(baseDirectory, relativePath, null);
        }

        public static string CombineRelativePath(string baseDirectory, string relativePath, Encoding nativeEncoding)
        {
            return System.IO.Path.Combine(baseDirectory, relativePath);
        }

        public static string CombineFileName(string baseDirectory, string fileName)
        {
            return CombineFileName(baseDirectory, fileName, null);
        }

        public static string CombineFileName(string baseDirectory, string fileName, Encoding nativeEncoding)
        {
            return System.IO.Path.Combine(baseDirectory, fileName);
        }
    }
}
