class Zyterm < Formula
  desc "Serial terminal with scripts, sessions and file transfer"
  homepage "https://github.com/iskandarputra/zyterm"
  url "https://github.com/iskandarputra/zyterm/archive/refs/tags/v1.7.0.tar.gz"
  sha256 "775493b7a1a3cfa8042fac38cd61a03cfb97f763f253317313790b3634650a12"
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
