{
  description = "ctron — lightweight ASUS laptop control center (fullscreen TUI + headless CLI, notcurses only)";

  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";

  outputs = { self, nixpkgs }:
    let
      systems = [ "x86_64-linux" "aarch64-linux" ];
      forAll = nixpkgs.lib.genAttrs systems;
    in {
      packages = forAll (system:
        let pkgs = nixpkgs.legacyPackages.${system};
        in {
          ctron = pkgs.callPackage ./nix/package.nix { src = self; };
          default = self.packages.${system}.ctron;
        });

      overlays.default = final: _prev: {
        ctron = final.callPackage ./nix/package.nix { src = self; };
      };

      # programs.ctron: package + group + sysfs write access + sudo rule +
      # optional boot/resume units (README, "NixOS").
      nixosModules.default = import ./nix/module.nix self;
      nixosModules.ctron = self.nixosModules.default;

      apps = forAll (system: {
        default = {
          type = "app";
          program = "${self.packages.${system}.ctron}/bin/ctron";
        };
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
