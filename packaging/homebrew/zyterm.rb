class Zyterm < Formula
  desc "Serial terminal with scripts, sessions and file transfer"
  homepage "https://github.com/iskandarputra/zyterm"
  url "https://github.com/iskandarputra/zyterm/archive/refs/tags/v1.8.0.tar.gz"
  sha256 "968be5b3f43a4e6fb05e014733c2f3aba81f50229289a19b18ce178bbe293427"
  license "MIT"

  def install
    system "make", "install", "PREFIX=#{prefix}",
           "BASHCOMPDIR=#{bash_completion}", "ZSHCOMPDIR=#{zsh_completion}",
           "FISHCOMPDIR=#{fish_completion}"
  end

  test do
    assert_match version.to_s, shell_output("#{bin}/zyterm --version")
    (testpath/"ok.zs").write "send \"x\"\n"
    assert_match "OK", shell_output("#{bin}/zyterm --script-check ok.zs")
    (testpath/"bad.zs").write "bogus\n"
    assert_match "unknown command", shell_output("#{bin}/zyterm --script-check bad.zs 2>&1", 1)
  end
end
