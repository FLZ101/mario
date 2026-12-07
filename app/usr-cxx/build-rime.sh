#!/usr/bin/env bash
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
source_root="${RIME_SOURCE_ROOT:-$root/app/usr-cxx/rime-sources}"
boost_include="${BOOST_INCLUDE_DIR:-$root/app/usr-cxx/boost-1.83.0}"
build_root="${RIME_BUILD_ROOT:-$root/app/usr-cxx/rime-build}"
cc="${CC:-$root/util/mario-musl-cc}"
cxx="${CXX:-$root/util/mario-musl-c++}"
rime_source="$source_root/librime"
yaml_source="$source_root/src/yaml-cpp-0.8.0"
leveldb_source="$source_root/src/leveldb-1.23"
marisa_source="$source_root/src/marisa-trie-0.2.6"
opencc_source="$source_root/src/OpenCC-ver.1.1.7"
prefix="$build_root/prefix"
toolchain="$build_root/mario-toolchain.cmake"
jobs="${JOBS:-2}"

check_revision() {
	local source="$1"
	local expected="$2"
	local revision
	if [[ ! -d "$source/.git" ]]; then
		printf 'Missing pinned Rime source repository: %s\n' "$source" >&2
		exit 1
	fi
	revision="$(git -C "$source" rev-parse HEAD)"
	if [[ "$revision" != "$expected" ]]; then
		printf 'Unexpected source revision in %s: %s\n' "$source" "$revision" >&2
		exit 1
	fi
}

for path in "$rime_source/CMakeLists.txt" "$yaml_source/CMakeLists.txt" \
	"$leveldb_source/CMakeLists.txt" "$marisa_source/lib" \
	"$opencc_source/CMakeLists.txt" "$boost_include/boost/version.hpp"; do
	if [[ ! -e "$path" ]]; then
		printf 'Missing pinned Rime build input: %s\n' "$path" >&2
		exit 1
	fi
done

check_revision "$rime_source" 492eec0fb6201fa0cf07fe0efd817398392525aa
check_revision "$yaml_source" f7320141120f720aecc4c32be25586e7da9eb978
check_revision "$leveldb_source" 99b3c03b3284f5886f9ef9a4ef703d57373e61be
check_revision "$marisa_source" e54f296bb52d16693931c8b963744931ef1e37f7
check_revision "$opencc_source" e5d6c5f1b78e28a5797e7ad3ede3513314e544b7
patch_file="$root/app/usr-cxx/ime/rime-mapped-file-create.patch"
if ! git -C "$rime_source" apply --reverse --check "$patch_file"; then
	git -C "$rime_source" apply "$patch_file"
fi
if ! grep -Fq '#define BOOST_LIB_VERSION "1_83"' \
	"$boost_include/boost/version.hpp"; then
	printf 'Expected Boost 1.83 headers in %s\n' "$boost_include" >&2
	exit 1
fi

mkdir -p "$build_root" "$prefix/lib" "$prefix/include" \
	"$build_root/marisa-obj"
toolchain_tmp="$toolchain.tmp"
cat > "$toolchain_tmp" <<EOF
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR i686)
set(CMAKE_C_COMPILER "$cc")
set(CMAKE_CXX_COMPILER "$cxx")
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
set(CMAKE_FIND_ROOT_PATH "$prefix")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
EOF
if ! cmp -s "$toolchain_tmp" "$toolchain"; then
	mv "$toolchain_tmp" "$toolchain"
else
	rm "$toolchain_tmp"
fi

cmake -S "$yaml_source" -B "$build_root/yaml-cpp" \
	-DCMAKE_TOOLCHAIN_FILE="$toolchain" \
	-DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_FLAGS_RELEASE='-O2 -DNDEBUG' \
	-DCMAKE_INSTALL_PREFIX="$prefix" -DYAML_BUILD_SHARED_LIBS=OFF \
	-DYAML_CPP_BUILD_TESTS=OFF -DYAML_CPP_BUILD_TOOLS=OFF \
	-DYAML_CPP_BUILD_CONTRIB=OFF -DYAML_CPP_INSTALL=ON \
	-DCMAKE_POLICY_VERSION_MINIMUM=3.5
cmake --build "$build_root/yaml-cpp" --target install --parallel "$jobs"

cmake -S "$leveldb_source" -B "$build_root/leveldb" \
	-DCMAKE_TOOLCHAIN_FILE="$toolchain" \
	-DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_FLAGS_RELEASE='-O2 -DNDEBUG' \
	-DCMAKE_INSTALL_PREFIX="$prefix" -DBUILD_SHARED_LIBS=OFF \
	-DLEVELDB_BUILD_TESTS=OFF -DLEVELDB_BUILD_BENCHMARKS=OFF \
	-DLEVELDB_INSTALL=ON -DHAVE_CRC32C:BOOL=OFF \
	-DHAVE_SNAPPY:BOOL=OFF -DHAVE_TCMALLOC:BOOL=OFF
cmake --build "$build_root/leveldb" --target install --parallel "$jobs"

export RIME_MARISA_SOURCE="$marisa_source"
export RIME_MARISA_OBJECTS="$build_root/marisa-obj"
export RIME_CXX="$cxx"
rm -f "$build_root/marisa-obj"/*.o
find "$marisa_source/lib" -name '*.cc' -print0 | sort -z | \
	xargs -0 -r -n1 -P "$jobs" bash -c '
	source="$1"
	relative="${source#"$RIME_MARISA_SOURCE/lib/"}"
	object="$RIME_MARISA_OBJECTS/${relative//\//_}.o"
	"$RIME_CXX" -std=c++11 -O2 -DNDEBUG \
		-I"$RIME_MARISA_SOURCE/include" -I"$RIME_MARISA_SOURCE/lib" \
		-c "$source" -o "$object"
' _
ar rcsD "$prefix/lib/libmarisa.a" "$build_root/marisa-obj"/*.o
cp -a "$marisa_source/include/marisa.h" \
	"$marisa_source/include/marisa" "$prefix/include/"

cmake -S "$opencc_source" -B "$build_root/opencc" \
	-DCMAKE_TOOLCHAIN_FILE="$toolchain" \
	-DCMAKE_BUILD_TYPE=Release \
	-DCMAKE_CXX_FLAGS="-I$prefix/include -fpermissive" \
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

"$cc" -std=c11 -I"$rime_source/src" \
	-c "$root/app/usr-cxx/ime/rime_probe.c" -o "$build_root/rime-probe.o"
"$cxx" -static -Wl,--start-group \
	"$build_root/rime-probe.o" "$build_root/librime/lib/librime.a" \
	"$prefix/lib/libyaml-cpp.a" "$prefix/lib/libleveldb.a" \
	"$prefix/lib/libmarisa.a" "$prefix/lib/libopencc.a" \
	-Wl,--end-group -pthread -o "$build_root/rime-probe"
strip --strip-all "$build_root/rime-probe"
printf 'Target probe: %s\n' "$build_root/rime-probe"
