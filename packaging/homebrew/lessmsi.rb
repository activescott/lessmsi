class Lessmsi < Formula
  desc "Native C/C++ utility to view, audit, diff, extract, and edit MSI/MSM/MSP files"
  homepage "https://github.com/testednation/lessmsi"
  url "https://github.com/testednation/lessmsi/archive/refs/tags/v3.2.0.tar.gz"
  sha256 "b608904c0bb71cabde8a277bf3d15197e55a7da8734d80b07dabb81e99cc7abf"
  license "MIT"
  head "https://github.com/testednation/lessmsi.git", branch: "master"

  depends_on "cmake" => :build

  def install
    system "cmake", "-S", ".", "-B", "build",
           "-DCMAKE_BUILD_TYPE=Release",
           "-DLESSMSI_BUILD_TESTS=OFF",
           *std_cmake_args
    system "cmake", "--build", "build", "--parallel"
    bin.install "build/lessmsi"
    lib.install Dir["build/liblessmsi*.dylib", "build/liblessmsi*.so*"]
    (include/"lessmsi").install "include/lessmsi/lessmsi_c.h"
  end

  test do
    assert_match "lessmsi #{version}", shell_output("#{bin}/lessmsi --version")
  end
end
