# Homebrew formula for svlens @SVLENS_VERSION@.
# --- template notes (removed by render-formula.sh) ---
# This file is a TEMPLATE and is not installable as is. @SVLENS_VERSION@ and
# @SVLENS_SOURCE_SHA256@ are filled in by packaging/homebrew/render-formula.sh.
# For every v* tag the release-artifacts workflow
# (.github/workflows/release.yml) downloads the GitHub source tarball for the
# tag, renders this file with that tarball's SHA256, prints the sha256 line,
# and attaches the result as `svlens.rb` to the GitHub release. The checksum
# is of the source tarball, not of the prebuilt binary archives: the formula
# builds from source. See packaging/homebrew/README.md.
# --- end template notes ---
#
# Copy this file into a tap's Formula/ directory, then:
#   brew install <tap-user>/<tap-name>/svlens
class Svlens < Formula
  desc "Unified structural analysis toolkit for SystemVerilog (slang-backed)"
  homepage "https://github.com/babyworm/svlens"
  url "https://github.com/babyworm/svlens/archive/refs/tags/v@SVLENS_VERSION@.tar.gz"
  sha256 "@SVLENS_SOURCE_SHA256@"
  license "MIT"
  head "https://github.com/babyworm/svlens.git", branch: "main"

  depends_on "cmake" => :build
  depends_on "catch2" => :build
  depends_on "fmt"
  depends_on "yaml-cpp"

  # There is no Homebrew slang formula, so slang v10 is built from source by
  # scripts/setup-deps.sh into buildpath/.deps (it clones slang from GitHub)
  # and linked statically; svlens itself is configured with
  # SVLENS_FETCH_DEPS=OFF so CMake fetches nothing else.

  def install
    system "./scripts/setup-deps.sh", "--prefix", "#{buildpath}/.deps"

    # Use an explicit list rather than %W[] because the CMAKE_PREFIX_PATH
    # argument carries a literal semicolon, which %W[] happens to preserve
    # but only because whitespace (not semicolons) is the split delimiter.
    # Explicit quoting makes that contract local to this file.
    args = std_cmake_args + [
      "-DCMAKE_BUILD_TYPE=Release",
      "-DCMAKE_PREFIX_PATH=#{buildpath}/.deps;#{HOMEBREW_PREFIX}",
      "-DSVLENS_FETCH_DEPS=OFF",
    ]

    system "cmake", "-B", "build", *args
    system "cmake", "--build", "build", "--parallel"
    system "cmake", "--install", "build", "--prefix", prefix
  end

  # tests/test_packaging.sh runs these same commands against the built CLI,
  # so keep the two in step.
  test do
    # A --HEAD keg's version is HEAD-<sha>, but the binary reports the CMake
    # project version, so only a stable keg can match its own version.
    if version.to_s.start_with?("HEAD")
      assert_match(/^svlens \d+\.\d+\.\d+$/, shell_output("#{bin}/svlens --version"))
    else
      assert_match "svlens #{version}", shell_output("#{bin}/svlens --version")
    end
    (testpath/"top.sv").write <<~SV
      module top(input logic clk, input logic d, output logic q);
        always_ff @(posedge clk) q <= d;
      endmodule
    SV
    system bin/"svlens", "conn", "top.sv", "--top", "top", "--format", "json", "-o", "out"
    assert_match "\"top\": \"top\"", (testpath/"out/connect_report.json").read
    assert_path_exists doc/"cli-help.md"
  end
end
