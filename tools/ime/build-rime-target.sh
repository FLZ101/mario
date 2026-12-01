#!/usr/bin/env bash
set -euo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
source_root="${RIME_SOURCE_ROOT:?Set RIME_SOURCE_ROOT to the pinned source tree}"
boost_include="${BOOST_INCLUDE_DIR:?Set BOOST_INCLUDE_DIR to Boost 1.83 headers}"
build_root="${RIME_BUILD_ROOT:-/tmp/mario-rime-target}"
rime_source="$source_root/librime"
yaml_source="$source_root/src/yaml-cpp-0.8.0"
leveldb_source="$source_root/src/leveldb-1.23"
marisa_source="$source_root/src/marisa-trie-0.2.6"
opencc_source="$source_root/src/OpenCC-ver.1.1.7"
prefix="$build_root/prefix"
toolchain="$build_root/mario-toolchain.cmake"
jobs="${JOBS:-2}"

for path in "$rime_source/CMakeLists.txt" "$yaml_source/CMakeLists.txt" \
	"$leveldb_source/CMakeLists.txt" "$marisa_source/lib" \
	"$opencc_source/CMakeLists.txt" "$boost_include/boost/version.hpp"; do
	if [[ ! -e "$path" ]]; then
		printf 'Missing pinned Rime build input: %s\n' "$path" >&2
		exit 1
	fi
done

revision="$(git -C "$rime_source" rev-parse HEAD)"
if [[ "$revision" != 492eec0fb6201fa0cf07fe0efd817398392525aa ]]; then
	printf 'Unexpected librime revision: %s\n' "$revision" >&2
	exit 1
fi
if ! grep -Fq '#define BOOST_LIB_VERSION "1_83"' \
	"$boost_include/boost/version.hpp"; then
	printf 'Expected Boost 1.83 headers in %s\n' "$boost_include" >&2
	exit 1
fi

mkdir -p "$build_root" "$prefix/lib" "$prefix/include" \
	"$build_root/marisa-obj"
cat > "$toolchain" <<EOF
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR i686)
set(CMAKE_C_COMPILER "$repo_root/util/mario-musl-cc")
set(CMAKE_CXX_COMPILER "$repo_root/util/mario-musl-c++")
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
set(CMAKE_FIND_ROOT_PATH "$prefix")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
EOF

cmake -S "$yaml_source" -B "$build_root/yaml-cpp" \
	-DCMAKE_TOOLCHAIN_FILE="$toolchain" \
	-DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_FLAGS_RELEASE='-O2 -DNDEBUG' \
	-DCMAKE_INSTALL_PREFIX="$prefix" -DYAML_BUILD_SHARED_LIBS=OFF \
	-DYAML_CPP_BUILD_TESTS=OFF -DYAML_CPP_BUILD_TOOLS=OFF \
	-DYAML_CPP_BUILD_CONTRIB=OFF -DYAML_CPP_INSTALL=ON
cmake --build "$build_root/yaml-cpp" --target install --parallel "$jobs"

cmake -S "$leveldb_source" -B "$build_root/leveldb" \
	-DCMAKE_TOOLCHAIN_FILE="$toolchain" \
	-DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_FLAGS_RELEASE='-O2 -DNDEBUG' \
	-DCMAKE_INSTALL_PREFIX="$prefix" -DBUILD_SHARED_LIBS=OFF \
	-DLEVELDB_BUILD_TESTS=OFF -DLEVELDB_BUILD_BENCHMARKS=OFF \
	-DLEVELDB_INSTALL=ON -DHAVE_CRC32C:BOOL=OFF \
	-DHAVE_SNAPPY:BOOL=OFF -DHAVE_TCMALLOC:BOOL=OFF
cmake --build "$build_root/leveldb" --target install --parallel "$jobs"

while IFS= read -r -d '' source; do
	relative="${source#"$marisa_source/lib/"}"
	object="$build_root/marisa-obj/${relative//\//_}.o"
	"$repo_root/util/mario-musl-c++" -std=c++11 -O2 -DNDEBUG \
		-I"$marisa_source/include" -I"$marisa_source/lib" \
		-c "$source" -o "$object"
done < <(find "$marisa_source/lib" -name '*.cc' -print0 | sort -z)
ar rcs "$prefix/lib/libmarisa.a" "$build_root/marisa-obj"/*.o
cp -a "$marisa_source/include/marisa.h" \
	"$marisa_source/include/marisa" "$prefix/include/"

cmake -S "$opencc_source" -B "$build_root/opencc" \
	-DCMAKE_TOOLCHAIN_FILE="$toolchain" \
	-DCMAKE_BUILD_TYPE=Release \
	-DCMAKE_CXX_FLAGS="-I$prefix/include" \
	-DCMAKE_CXX_FLAGS_RELEASE='-O2 -DNDEBUG' \
	-DCMAKE_EXE_LINKER_FLAGS="-L$prefix/lib" \
	-DCMAKE_INSTALL_PREFIX="$prefix" -DLIBMARISA="$prefix/lib/libmarisa.a" \
	-DBUILD_SHARED_LIBS=OFF -DENABLE_GTEST=OFF -DENABLE_BENCHMARK=OFF \
	-DENABLE_DARTS=OFF -DUSE_SYSTEM_MARISA=ON \
	-DUSE_SYSTEM_RAPIDJSON=OFF -DUSE_SYSTEM_TCLAP=OFF \
	-DUSE_SYSTEM_PYBIND11=OFF -DUSE_SYSTEM_GTEST=OFF \
	-DUSE_SYSTEM_GOOGLE_BENCHMARK=OFF
cmake --build "$build_root/opencc" --target libopencc --parallel "$jobs"
mkdir -p "$prefix/include/opencc"
cp "$build_root/opencc/src/libopencc.a" "$prefix/lib/libopencc.a"
cp "$opencc_source/src/"*.hpp "$prefix/include/opencc/"
cp "$opencc_source/src/opencc.h" \
	"$build_root/opencc/src/opencc_config.h" "$prefix/include/opencc/"

cmake -S "$rime_source" -B "$build_root/librime" \
	-DCMAKE_TOOLCHAIN_FILE="$toolchain" \
	-DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_FLAGS_RELEASE='-O2 -DNDEBUG' \
	-DCMAKE_PREFIX_PATH="$prefix" -DBoost_INCLUDE_DIR="$boost_include" \
	-DBUILD_SHARED_LIBS=OFF -DBUILD_STATIC=ON -DBUILD_DATA=OFF \
	-DBUILD_SAMPLE=OFF -DBUILD_TEST=OFF -DBUILD_SEPARATE_LIBS=OFF \
	-DENABLE_LOGGING=OFF -DENABLE_THREADING=ON -DENABLE_TIMESTAMP=OFF \
	-DLevelDb_INCLUDE_PATH="$prefix/include" \
	-DLevelDb_LIBRARY="$prefix/lib/libleveldb.a" \
	-DYamlCpp_INCLUDE_PATH="$prefix/include" \
	-DYamlCpp_LIBRARY="$prefix/lib/libyaml-cpp.a" \
	-DMarisa_INCLUDE_PATH="$prefix/include" \
	-DMarisa_LIBRARY="$prefix/lib/libmarisa.a" \
	-DOpencc_INCLUDE_PATH="$prefix/include" \
	-DOpencc_LIBRARY="$prefix/lib/libopencc.a" \
	-DENABLE_EXTERNAL_PLUGINS=OFF -DENABLE_ASAN=OFF
cmake --build "$build_root/librime" --target rime-static --parallel "$jobs"

"$repo_root/util/mario-musl-cc" -std=c11 -I"$rime_source/src" \
	-c "$repo_root/tools/ime/rime_probe.c" -o "$build_root/rime-probe.o"
"$repo_root/util/mario-musl-c++" -static -Wl,--start-group \
	"$build_root/rime-probe.o" "$build_root/librime/lib/librime.a" \
	"$prefix/lib/libyaml-cpp.a" "$prefix/lib/libleveldb.a" \
	"$prefix/lib/libmarisa.a" "$prefix/lib/libopencc.a" \
	-Wl,--end-group -pthread -o "$build_root/rime-probe"
strip --strip-all "$build_root/rime-probe"
printf 'Target probe: %s\n' "$build_root/rime-probe"
