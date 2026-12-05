class TfeCode < Formula
  desc "Role-tree code editor and structural renderer for AI coding agents"
  homepage "https://github.com/Artem535/TFEngineCode"
  version "0.7.0"
  license "MIT"

  on_macos do
    on_arm do
      url "https://github.com/Artem535/TFEngineCode/releases/download/v0.7.0/tfe-code-aarch64-apple-darwin.tar.gz"
      sha256 "8615568fc9c247274b67202cf1afb93b6290bfcf74a0e38917a9ddcd5467315b"
    end
  end

  on_linux do
    on_arm do
      url "https://github.com/Artem535/TFEngineCode/releases/download/v0.7.0/tfe-code-aarch64-unknown-linux-gnu.tar.gz"
      sha256 "9197a2610c91eb2391527a6faf3fd3e325b166249f8b77eca61ae66280b2521c"
    end
    on_intel do
      url "https://github.com/Artem535/TFEngineCode/releases/download/v0.7.0/tfe-code-x86_64-unknown-linux-gnu.tar.gz"
      sha256 "e2a739781bad5de32585114baf232a56882a4d2be9ef3ad48d46aa6d46700ca0"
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
