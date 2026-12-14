add_executable(b32_insntest insn/insntest.c)
target_include_directories(b32_insntest PRIVATE insn)
target_link_libraries(b32_insntest PRIVATE bridge32)
target_compile_options(b32_insntest PRIVATE ${B32_WARN})

add_executable(b32_unit
  unit/main.c
  unit/test_mem.c
  unit/test_flags.c
  unit/test_int.c
  unit/test_cpu.c
  unit/test_hle.c
  unit/test_loader.c
)
target_include_directories(b32_unit PRIVATE harness ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(b32_unit PRIVATE bridge32)
target_compile_options(b32_unit PRIVATE ${B32_WARN})

add_test(NAME unit COMMAND b32_unit)
add_test(NAME insn_golden
  COMMAND b32_insntest ${CMAKE_CURRENT_SOURCE_DIR}/insn/vectors/golden.b32v)

