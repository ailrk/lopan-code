{
  description = "lopan-code - reads a folder of code for lopan";

  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";

  outputs = { self, nixpkgs }:
    let
      systems = [ "x86_64-linux" "aarch64-linux" "aarch64-darwin" ];
      forAll = f: nixpkgs.lib.genAttrs systems (system: f nixpkgs.legacyPackages.${system});
      # the languages lopan-ts can read: a grammar here, a query in lang/.
      # (a name with _ is the grammar tree-sitter-<name with ->)
      languages = [
        "c" "cpp" "javascript" "typescript" "tsx" "haskell"
        "python" "go" "java" "kotlin" "c_sharp" "rust" "ruby" "lua" "zig"
        "ocaml" "ocaml_interface" "scheme" "commonlisp" "lean" "rocq" "nasm" "gas"
        "php" "scala" "swift" "bash" "elixir" "clojure" "agda" "nix" "wat" "wast" "sml"
      ];
      # the version, in one place: VERSION
      number = nixpkgs.lib.removeSuffix "\n" (builtins.readFile ./VERSION);
      # Between releases it is said with the commit (tools/version.sh). A
      # flake doesn't see the tags, so the changelog tells: at a release
      # nothing stands under "Unreleased".
      released = nixpkgs.lib.hasInfix "## Unreleased\n\n## ${number}\n" (builtins.readFile ./CHANGELOG.md);
      commit = self.shortRev or self.dirtyShortRev or "";
      version = if released || commit == "" then number else "${number}+${commit}";
      grammarsOf = pkgs: pkgs.linkFarm "lopan-grammars" (map (l: {
        name = "${l}.so";
        path = "${pkgs.tree-sitter-grammars."tree-sitter-${builtins.replaceStrings [ "_" ] [ "-" ] l}"}/parser";
      }) languages);
    in
    {
      # for lopan, which makes its page and its Windows build of these sources
      lib = { inherit languages version; };

      packages = forAll (pkgs: rec {
        grammars = grammarsOf pkgs;
        lopan-code = pkgs.stdenv.mkDerivation {
          pname = "lopan-code";
          inherit version;
          LOPAN_VERSION = version;
          src = pkgs.lib.cleanSource ./.;
          nativeBuildInputs = [ pkgs.just pkgs.pkg-config ];
          buildInputs = [ pkgs.tree-sitter ];
          LOPAN_GRAMMARS = grammars;
          buildPhase = ''
            runHook preBuild
            just cc=$CC dist
            runHook postBuild
          '';
          doCheck = false; # who installs it runs no tests: checks.tests does
          installPhase = ''
            install -Dm755 dist/lopan-code $out/bin/lopan-code
            install -Dm755 dist/lopan-ts $out/bin/lopan-ts
            mkdir -p $out/share/lopan
            cp -rL dist/lang/* $out/share/lopan/
          '';
          meta.mainProgram = "lopan-code";
        };
        default = lopan-code;
      } // pkgs.lib.optionalAttrs (pkgs.stdenv.hostPlatform.system == "x86_64-linux") {
        # not a program but a check: does it compile and link for macOS (tests/mac-build.sh)?
        mac-check = pkgs.runCommandCC "lopan-code-mac-check" {
          src = pkgs.lib.cleanSource ./.;
          nativeBuildInputs = [ pkgs.zig pkgs.just ];
          LOPAN_VERSION = version;
          TREE_SITTER_SRC = pkgs.tree-sitter.src;
        } ''
          cp -r $src lopan-code && chmod -R u+w lopan-code && cd lopan-code
          export HOME=$TMPDIR ZIG_GLOBAL_CACHE_DIR=$TMPDIR/zig ZIG_LOCAL_CACHE_DIR=$TMPDIR/zig
          sh tests/mac-build.sh $TMPDIR/mac
          touch $out
        '';
      });

      # the tests: the same package, built here with every test run on it (nix flake check, and CI)
      checks = forAll (pkgs: {
        tests = self.packages.${pkgs.stdenv.hostPlatform.system}.lopan-code.overrideAttrs {
          pname = "lopan-code-tests";
          nativeCheckInputs = [ pkgs.git pkgs.python3 pkgs.ps ];
          doCheck = true;
          checkPhase = "sh tests/run.sh dist/lopan-code && sh tests/golden.sh dist/lopan-code && just cc=$CC props";
        };
      });

      devShells = forAll (pkgs: {
        default = pkgs.mkShell {
          packages = with pkgs; [ just clang clang-tools pkg-config tree-sitter python3 ]
            ++ (if stdenv.hostPlatform.isLinux then [ gdb ] else [ lldb ]);
          LOPAN_GRAMMARS = grammarsOf pkgs;
        };
      });

      formatter = forAll (pkgs: pkgs.nixfmt-rfc-style);
    };
}
