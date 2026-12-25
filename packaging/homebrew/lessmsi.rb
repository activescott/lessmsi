class Lessmsi < Formula
  desc "Native C/C++ utility to view, audit, diff, extract, and edit MSI/MSM/MSP files"
  homepage "https://github.com/testednation/lessmsi"
  url "https://github.com/testednation/lessmsi/archive/refs/tags/v3.1.0.tar.gz"
  sha256 "cbc5efda1c1ddca7dd4de040be37f7262b912e1dc59b722ff408334bf7017cfb"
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
