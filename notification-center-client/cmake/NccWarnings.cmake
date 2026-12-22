# Warnings for our own targets only; third-party code (Catch2, httplib) keeps its own flags.
function(ncc_enable_warnings target)
    target_compile_options(${target} PRIVATE -Wall -Wextra)
endfunction()
