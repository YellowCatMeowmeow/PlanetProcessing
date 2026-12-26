# wgpu's Windows bindings carry an import library in the Cargo registry.
# Resolve its location from Cargo rather than assuming a registry hash or home.
execute_process(
  COMMAND "${CARGO}" metadata --format-version 1 --locked
          --filter-platform x86_64-pc-windows-msvc --manifest-path "${MANIFEST}"
  OUTPUT_VARIABLE metadata
  COMMAND_ERROR_IS_FATAL ANY
)
string(JSON package_count LENGTH "${metadata}" packages)
math(EXPR last_package "${package_count} - 1")
foreach(index RANGE "${last_package}")
  string(JSON name GET "${metadata}" packages ${index} name)
  if(name STREQUAL "windows_x86_64_msvc")
    string(JSON manifest GET "${metadata}" packages ${index} manifest_path)
    get_filename_component(root "${manifest}" DIRECTORY)
    if(EXISTS "${root}/lib/windows.0.52.0.lib")
      file(COPY_FILE "${root}/lib/windows.0.52.0.lib" "${OUTPUT}" ONLY_IF_DIFFERENT)
      return()
    endif()
  endif()
endforeach()
message(FATAL_ERROR "Cargo did not resolve the wgpu Windows import library (windows.0.52.0.lib).")
