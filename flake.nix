{
  description = "NiriCapture, screenshot capture and annotation for niri";

  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";

  outputs =
    { self, nixpkgs, ... }:
    let
      inherit (nixpkgs) lib;
      eachSystem = lib.genAttrs [ "x86_64-linux" "aarch64-linux" ];
      packageFor = system: nixpkgs.legacyPackages.${system}.callPackage ./nix/package.nix { src = self; };
    in
    {
      packages = eachSystem (
        system:
        let
          niricapture = packageFor system;
        in
        {
          default = niricapture;
          inherit niricapture;
        }
      );

      overlays.default = final: _prev: {
        niricapture = final.callPackage ./nix/package.nix { src = self; };
      };

      checks = eachSystem (system: {
        default = self.packages.${system}.niricapture;
      });
    };
}
