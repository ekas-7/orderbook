function(ob_test name)
  add_executable(${name} ${name}.cpp)
  target_link_libraries(${name} PRIVATE ob_flags)
  add_test(NAME ${name} COMMAND ${name})
endfunction()

ob_test(test_parser)
ob_test(test_book)
ob_test(test_differential_book)
