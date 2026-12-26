# Run after the module has been linked on macOS: stops the build if the module is linked to another copy of liblber than
# libldap is.  The module and libldap must use the same liblber.
#
# -DMODULE=<path> -DLDAP_LIBRARY=<path> -DOTOOL=<path>

# sets \a var to the install name of the library \a name that \a file is linked to, or to nothing
function(get_linked_library var file name)
    execute_process(COMMAND "${OTOOL}" -L "${file}" OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE rc)
    if (NOT rc EQUAL 0)
        message(FATAL_ERROR "cannot read the libraries of ${file}: ${err}")
    endif()
    # the first line names the file; each other line starts with white space
    if (out MATCHES "\n[ \t]+([^\n]*/${name}\\.[^/\n]*dylib) \\(")
        set(${var} "${CMAKE_MATCH_1}" PARENT_SCOPE)
    else()
        set(${var} "" PARENT_SCOPE)
    endif()
endfunction()

get_linked_library(used "${LDAP_LIBRARY}" "liblber")
get_linked_library(linked "${MODULE}" "liblber")
# the same file can have several names
get_filename_component(_used_path "${used}" REALPATH)
get_filename_component(_linked_path "${linked}" REALPATH)
if (used AND (NOT linked OR NOT _used_path STREQUAL _linked_path))
    message(FATAL_ERROR "${LDAP_LIBRARY} uses \"${used}\", but the module is linked to another copy of liblber "
        "(\"${linked}\"); set OpenLDAP_LIB_LBER to the liblber of this libldap")
endif()
