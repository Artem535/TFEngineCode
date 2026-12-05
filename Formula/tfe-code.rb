class TfeCode < Formula
  desc "Role-tree code editor and structural renderer for AI coding agents"
  homepage "https://github.com/Artem535/TFEngineCode"
  version "0.7.1"
  license "MIT"

  on_macos do
    on_arm do
      url "https://github.com/Artem535/TFEngineCode/releases/download/v0.7.1/tfe-code-aarch64-apple-darwin.tar.gz"
      sha256 "9f2b71999e39d356c9dd77b56d482476d27a1a2e6bc507c79dfa26fac3332611"
    end
  end

  on_linux do
    on_arm do
      url "https://github.com/Artem535/TFEngineCode/releases/download/v0.7.1/tfe-code-aarch64-unknown-linux-gnu.tar.gz"
      sha256 "fc308e89c7f3bbe79819a0371f7f6acd2c3188dcb4e7302c80af8aa0dad40a89"
    end
    on_intel do
      url "https://github.com/Artem535/TFEngineCode/releases/download/v0.7.1/tfe-code-x86_64-unknown-linux-gnu.tar.gz"
      sha256 "c575a04172b8d8dc24b44571916216cead1f162a3fccba21d334d71c8fb5ce72"
    end
  end

  def install
    libexec.install "tfe-code"
    Dir["libobjectbox*"].each do |lib|
      libexec.install lib
    end
    bin.install_symlink libexec/"tfe-code"
  end

  test do
    assert_match "Usage: tfe-code", shell_output("#{bin}/tfe-code help")
  end
end
