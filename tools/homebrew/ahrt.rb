# SPDX-License-Identifier: Apache-2.0
# Homebrew の formula(macOS 版をソースからビルドして入れる)。tap のリポジトリ naoya2k/homebrew-ahrt の
# Formula/ahrt.rb に写して使う:
#   brew tap naoya2k/ahrt
#   brew install --HEAD ahrt      # main の最新をビルドする
#   brew install ahrt             # 版のタグ(下の url と sha256)をビルドする
# 版を上げたら、url のタグと sha256(curl -L <url> | shasum -a 256)を書き換える。
# 手元でビルドするので、ダウンロードしたアプリとして Gatekeeper に止められることはない(署名・公証が要らない)
class Ahrt < Formula
  desc "Animated HDR terminal emulator with bloom, lens flares and fireworks"
  homepage "https://github.com/naoya2k/ahrt"
  license "Apache-2.0"
  head "https://github.com/naoya2k/ahrt.git", branch: "main"

  # 版のタグを打ったら、次の 2 行を有効にする(macOS 版は 0.11.0 より後の版から)
  # url "https://github.com/naoya2k/ahrt/archive/refs/tags/v0.12.0.tar.gz"
  # sha256 "<curl -L <url> | shasum -a 256 の値>"

  depends_on macos: :sonoma

  def install
    system "make", "-j#{ENV.make_jobs}", "PREFIX=#{prefix}", "install"
  end

  def caveats
    <<~EOS
      AHRT.app is in:
        #{opt_prefix}/AHRT.app
      Start it with `ahrt` in a terminal, or put it in /Applications:
        ln -sf #{opt_prefix}/AHRT.app /Applications/AHRT.app
    EOS
  end

  test do
    assert_match "AHRT", shell_output("#{bin}/ahrt --version")
  end
end
