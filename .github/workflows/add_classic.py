import yaml
p = 'build-xsdk.yml'
s = open(p).read()
classic = '''      - name: Build FILES oussi classic
        continue-on-error: true
        run: |
          set -euxo pipefail
          test -f app/filemanager/main.c
          mkdir -p out
          cmake -S app/filemanager -B build/classic -G Ninja \\
            -DCMAKE_TOOLCHAIN_FILE="$PWD/cmake/xsdk.cmake" \\
            -DXSDK_TOOLCHAIN="$HOME/xsdk-gcc" \\
            -DCMAKE_BUILD_TYPE=RelWithDebInfo -DUI_CLASSIC=ON
          cmake --build build/classic 2>&1 | tee out/classic-build.log
          cp build/classic/FILES_oussi.xex "out/FILES oussi classic.xex"

'''
marker = '      - name: Build FILES oussi glass'
assert s.count(marker) == 1
s = s.replace(marker, classic + marker)
yaml.safe_load(s)
open(p, 'w').write(s)
print('classic step back, non-blocking, YAML valid')
