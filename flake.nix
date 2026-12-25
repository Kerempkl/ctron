{
  description = "ctron — lightweight ASUS laptop control center (fullscreen TUI + headless CLI, notcurses only)";

  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";

  outputs = { self, nixpkgs }:
    let
      systems = [ "x86_64-linux" ];
      forAll = nixpkgs.lib.genAttrs systems;
    in {
      packages = forAll (system:
        let pkgs = nixpkgs.legacyPackages.${system};
        in {
          ctron = pkgs.stdenv.mkDerivation {
            pname = "ctron";
            # keep in sync with the root VERSION file — bumps ride the
            # release commit, and `make check-version` verifies this line
            # (see NEXT.md "Sürüm politikası")
            version = "0.18.2";
            src = self;
            nativeBuildInputs = [ pkgs.pkg-config ];
            buildInputs = [ pkgs.notcurses ];
            doCheck = true;
            checkTarget = "test";
            # plain Makefile (no configure); honors stdenv CFLAGS and installs
            # ctron, ctron-toggle, man page, and bash/zsh/fish completions
            installPhase = ''
              runHook preInstall
              make install PREFIX="$out" STRIP=0
              runHook postInstall
            '';
          };
          default = self.packages.${system}.ctron;
        });

      # the documented `nix-shell -p gcc pkg-config notcurses gnumake`
      # workflow, made permanent: `nix develop` then `make`
      devShells = forAll (system:
        let pkgs = nixpkgs.legacyPackages.${system};
        in {
          default = pkgs.mkShell {
            packages = with pkgs; [ gcc pkg-config notcurses gnumake ];
          };
        });
    };
}
