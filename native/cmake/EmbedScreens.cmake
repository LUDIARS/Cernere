# 画面 (native/web) を実行ファイルに埋め込む。cr_embed_screens(<target>) は、embedded_files() を持つ静的ライブラリを作る。
# 中身はアセンブラの .incbin でそのまま入れる。C++ の配列に直すより速く、組み立てに別の道具も要らない。
enable_language(ASM)

function(cr_embed_screens target)
  set(root "${CMAKE_CURRENT_SOURCE_DIR}/web")
  file(GLOB_RECURSE files CONFIGURE_DEPENDS "${root}/css/*" "${root}/js/*" "${root}/static/*")
  set(blobs "\t.section .rodata\n")
  set(declarations "")
  set(entries "")
  set(index 0)
  foreach(file IN LISTS files)
    file(RELATIVE_PATH path "${root}" "${file}")
    string(APPEND blobs "\t.global cr_screen_${index}\ncr_screen_${index}:\n\t.incbin \"${file}\"\n\t.global cr_screen_${index}_end\ncr_screen_${index}_end:\n\t.byte 0\n")
    string(APPEND declarations "extern const char cr_screen_${index}[];\nextern const char cr_screen_${index}_end[];\n")
    string(APPEND entries "\t\tfile(\"${path}\", cr_screen_${index}, cr_screen_${index}_end),\n")
    math(EXPR index "${index} + 1")
  endforeach()
  string(APPEND blobs "\t.section .note.GNU-stack,\"\",%progbits\n")
  set(assembly "${CMAKE_CURRENT_BINARY_DIR}/screen_files.S")
  set(table "${CMAKE_CURRENT_BINARY_DIR}/screen_files.cpp")
  file(CONFIGURE OUTPUT "${assembly}" CONTENT "${blobs}" @ONLY)
  file(CONFIGURE OUTPUT "${table}" @ONLY CONTENT "// cmake/EmbedScreens.cmake が作る。
#include <array>
#include \"app/screens.hpp\"

extern \"C\" {
${declarations}}

namespace cr::app::screens {

std::span<const File> embedded_files() {
	const auto file = [](std::string_view path, const char* begin, const char* end) { return File{path, {begin, end}}; };
	static const auto files = std::to_array<File>({
${entries}\t});
	return files;
}

} // namespace cr::app::screens
")
  set_source_files_properties("${assembly}" PROPERTIES OBJECT_DEPENDS "${files}")
  add_library(${target} STATIC "${assembly}" "${table}")
  target_link_libraries(${target} PUBLIC cr_app)
endfunction()
