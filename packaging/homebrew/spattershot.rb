cask "spattershot" do
  version "1.1.0"
  sha256 "d4340ffe37f92b6c4e5277468a71f9bda3243991fb57670e77ad3ff689ef80fa"

  url "https://github.com/ahmethacibalgil/spattershot/releases/download/v#{version}/SpatterShot-#{version}-arm64.dmg"
  name "SpatterShot"
  desc "0-Network macOS & Windows GPU auto-redact screenshot studio"
  homepage "https://github.com/ahmethacibalgil/spattershot"

  depends_on arch: :arm64
  depends_on macos: ">= :ventura"

  app "SpatterShot.app"

  postflight do
    # Remove quarantine automatically for ad-hoc signed builds prior to Developer ID notarization.
    system_command "/usr/bin/xattr",
                   args: ["-dr", "com.apple.quarantine", "#{appdir}/SpatterShot.app"],
                   must_succeed: false
  end

  zap trash: [
    "~/.cache/spattershot",
    "~/.config/spattershot",
  ]
end
