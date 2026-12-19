# cx for Nix: `nix run github:AKJ7/cortex -- --version`, `nix profile install github:AKJ7/cortex`.
#
# It installs the release archives as they are (no build), so `SHA256SUMS` identifies what it
# installed. packaging/nix/release.json names the release: the release workflow updates it
# through a pull request after each release.
{
  description = "cx, a package manager and build tool for C and C++";

  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";

  outputs = { self, nixpkgs }:
    let
      release = builtins.fromJSON (builtins.readFile ./packaging/nix/release.json);
      # Nix's system names, and cx's platform names (provision::host_platform()).
      platforms = {
        "x86_64-linux" = "linux-x86_64";
        "aarch64-linux" = "linux-aarch64";
        "x86_64-darwin" = "macos-x86_64";
        "aarch64-darwin" = "macos-aarch64";
      };
      forEachSystem = f: nixpkgs.lib.genAttrs (builtins.attrNames platforms)
        (system: f system nixpkgs.legacyPackages.${system});
    in
    {
      packages = forEachSystem (system: pkgs:
        let
          platform = platforms.${system};
          asset = release.assets.${platform} or (throw
            "cx: packaging/nix/release.json has no release for ${platform} yet");
          cx = pkgs.stdenvNoCC.mkDerivation {
            pname = "cx";
            version = release.version;
            src = pkgs.fetchurl { inherit (asset) url sha256; };
            sourceRoot = "cx-${release.version}-${platform}";
            dontConfigure = true;
            dontBuild = true;
            dontStrip = true;
            dontPatchELF = true; # Linux's programs are static
            installPhase = ''
              runHook preInstall
              install -Dm755 -t $out/bin cx cx-registry
              install -Dm644 completions/cx.bash $out/share/bash-completion/completions/cx
              install -Dm644 completions/_cx $out/share/zsh/site-functions/_cx
              install -Dm644 completions/cx.fish $out/share/fish/vendor_completions.d/cx.fish
              install -Dm644 -t $out/share/man/man1 share/man/man1/*.1
              # `cx self update` reads this and leaves the update to Nix.
              mkdir -p $out/share/cx
              echo 'Nix (`nix profile upgrade cx`, or update the flake input)' > $out/share/cx/install-channel
              runHook postInstall
            '';
            doInstallCheck = true;
            installCheckPhase = ''
              [ "$($out/bin/cx --version)" = "cx ${release.version}" ]
            '';
            meta = {
              description = "Package manager and build tool for C and C++";
              homepage = "https://github.com/AKJ7/cortex";
              license = pkgs.lib.licenses.asl20;
              mainProgram = "cx";
              platforms = [ system ];
              sourceProvenance = [ pkgs.lib.sourceTypes.binaryNativeCode ];
            };
          };
        in
        {
          inherit cx;
          default = cx;
        });

      apps = forEachSystem (system: _: {
        default = {
          type = "app";
          program = "${self.packages.${system}.cx}/bin/cx";
        };
      });
    };
}
