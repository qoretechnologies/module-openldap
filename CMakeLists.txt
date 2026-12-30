cmake_minimum_required(VERSION 3.5...3.31)

project(qore-openldap-module)

set (VERSION_MAJOR 2)
set (VERSION_MINOR 1)
set (VERSION_PATCH 0)

if (${VERSION_PATCH})
    set(PROJECT_VERSION "${VERSION_MAJOR}.${VERSION_MINOR}.${VERSION_PATCH}")
else()
    set(PROJECT_VERSION "${VERSION_MAJOR}.${VERSION_MINOR}")
endif()

if (POLICY CMP0074)
    cmake_policy(SET CMP0074 NEW)
endif()

include(CheckCXXCompilerFlag)
include(GNUInstallDirs)

set(CMAKE_MODULE_PATH ${CMAKE_SOURCE_DIR}/cmake)
find_package(Qore 2.3 REQUIRED)
option(QORE_OPENLDAP_STRICT_DOCS "Fail OpenLDAP documentation builds on warnings" OFF)

if (APPLE)
    set(CMAKE_FIND_FRAMEWORK NEVER)
endif()

find_package(OpenLDAP REQUIRED)

# Cyrus SASL is required: openldap-module.h unconditionally #includes <sasl/sasl.h>
# and the module uses SASL_SEC_* macros from it
find_path(SASL2_INCLUDE_DIR sasl/sasl.h)
find_library(SASL2_LIBRARY NAMES sasl2)
if(NOT SASL2_INCLUDE_DIR)
    message(FATAL_ERROR "Cyrus SASL development headers (sasl/sasl.h) are required but not found")
endif()
message(STATUS "Found Cyrus SASL header: ${SASL2_INCLUDE_DIR}")
if(SASL2_LIBRARY)
    message(STATUS "Found Cyrus SASL library: ${SASL2_LIBRARY}")
endif()

# Probe for OpenLDAP SASL channel binding support (added in OpenLDAP 2.6)
include(CheckSymbolExists)
set(_saved_cmake_required_includes "${CMAKE_REQUIRED_INCLUDES}")
list(APPEND CMAKE_REQUIRED_INCLUDES ${OpenLDAP_INCLUDE_DIR} ${SASL2_INCLUDE_DIR})

# ldap_connect() is not in earlier versions
include(CheckCXXSourceCompiles)
check_cxx_source_compiles("#include <ldap.h>
    #if LDAP_VENDOR_VERSION < 20504
    #error too old
    #endif
    int main() { return 0; }"
    HAVE_OPENLDAP_2_5_4)
if (NOT HAVE_OPENLDAP_2_5_4)
    message(FATAL_ERROR "OpenLDAP 2.5.4 or later is required; the headers in ${OpenLDAP_INCLUDE_DIR} are from an earlier version")
endif()

check_symbol_exists(LDAP_OPT_X_SASL_CBINDING "ldap.h" HAVE_LDAP_SASL_CBINDING)
set(CMAKE_REQUIRED_INCLUDES "${_saved_cmake_required_includes}")
unset(_saved_cmake_required_includes)
if(HAVE_LDAP_SASL_CBINDING)
    message(STATUS "OpenLDAP SASL channel binding: supported")
else()
    message(STATUS "OpenLDAP SASL channel binding: not supported (requires OpenLDAP 2.6+)")
endif()

if (DEFINED ENV{OpenLDAP_LIB_R})
    set(OpenLDAP_LIB_R $ENV{OpenLDAP_LIB_R})
endif()
message(STATUS "found lib ${OpenLDAP_LIB_R}")

# Bind libldap in isolation where the platform has RTLD_DEEPBIND (glibc): another module's library, loaded by the
# global scope that Qore loads modules into, can export symbols with the names of libldap's and win over them (Oracle's
# libclntsh exports ldap_* and ber_*; #1043).  See src/ldap-api.h.
option(QORE_OPENLDAP_ISOLATE "Isolate LDAP and BER symbols on Linux" ON)
set(QORE_OPENLDAP_LINK_LIBS ${OpenLDAP_LIB_R})
if (QORE_OPENLDAP_ISOLATE)
    include(CheckCXXSourceCompiles)
    set(_saved_cmake_required_definitions "${CMAKE_REQUIRED_DEFINITIONS}")
    set(_saved_cmake_required_libraries "${CMAKE_REQUIRED_LIBRARIES}")
    set(CMAKE_REQUIRED_DEFINITIONS -D_GNU_SOURCE)
    set(CMAKE_REQUIRED_LIBRARIES ${CMAKE_DL_LIBS})
    check_cxx_source_compiles("#include <dlfcn.h>
        int main() { void* h = dlopen(\"x\", RTLD_NOW | RTLD_LOCAL | RTLD_DEEPBIND); return h ? 0 : 1; }"
        HAVE_RTLD_DEEPBIND)
    set(CMAKE_REQUIRED_DEFINITIONS "${_saved_cmake_required_definitions}")
    set(CMAKE_REQUIRED_LIBRARIES "${_saved_cmake_required_libraries}")
    if (HAVE_RTLD_DEEPBIND)
        # the names that libldap is opened by: its soname (from the library found), then the common ones
        set(_ldap_names)
        find_program(_ldap_readelf NAMES readelf)
        if (_ldap_readelf)
            execute_process(COMMAND ${_ldap_readelf} -d ${OpenLDAP_LIB_R}
                OUTPUT_VARIABLE _ldap_dynamic ERROR_QUIET)
            string(REGEX MATCH "Library soname: \\[([^]]+)\\]" _ldap_soname_match "${_ldap_dynamic}")
            if (CMAKE_MATCH_1)
                list(APPEND _ldap_names "\"${CMAKE_MATCH_1}\"")
            endif()
        endif()
        list(APPEND _ldap_names "\"libldap.so.2\"" "\"libldap_r.so.2\"" "\"${OpenLDAP_LIB_R}\"")
        list(REMOVE_DUPLICATES _ldap_names)
        string(REPLACE ";" ", " _ldap_names_str "${_ldap_names}")
        add_definitions(-DQORE_OPENLDAP_ISOLATE "-DQORE_OPENLDAP_DLOPEN_NAMES=${_ldap_names_str}")
        set(QORE_OPENLDAP_LINK_LIBS ${CMAKE_DL_LIBS})
        message(STATUS "OpenLDAP is bound in isolation (RTLD_DEEPBIND), opened as: ${_ldap_names_str}")
    elseif (CMAKE_SYSTEM_NAME STREQUAL "Linux")
        # musl has no deep binding. dlsym(handle) selects the right entry points but libldap's own
        # ldap_* and ber_* relocations would still bind to a previously loaded Oracle client (#9976).
        # Keep both archives private so neither load order can interpose the other's calls.
        get_filename_component(_ldap_dir "${OpenLDAP_LIB_R}" DIRECTORY)
        find_file(_ldap_archive NAMES libldap_r.a libldap.a PATHS "${_ldap_dir}" NO_DEFAULT_PATH)
        find_file(_lber_archive NAMES liblber.a PATHS "${_ldap_dir}" NO_DEFAULT_PATH)
        if (NOT _ldap_archive OR NOT _lber_archive)
            message(FATAL_ERROR "OpenLDAP isolation without RTLD_DEEPBIND needs libldap.a and liblber.a")
        endif()
        find_package(PkgConfig REQUIRED)
        pkg_check_modules(_ldap_pc REQUIRED ldap)
        set(_ldap_deps ${_ldap_pc_STATIC_LIBRARIES})
        list(REMOVE_ITEM _ldap_deps ldap ldap_r lber)
        get_filename_component(_ldap_name "${_ldap_archive}" NAME)
        set(QORE_OPENLDAP_LINK_LIBS "${_ldap_archive}" "${_lber_archive}" ${_ldap_deps}
            "-Wl,--exclude-libs,${_ldap_name}:liblber.a" "-Wl,--wrap=stderr")
        add_definitions(-DQORE_OPENLDAP_PRIVATE_ARCHIVES)
        message(STATUS "OpenLDAP is bound in isolation (private LDAP and BER archives)")
    else()
        message(STATUS "OpenLDAP is linked directly (no RTLD_DEEPBIND)")
    endif()
endif()

# The module calls liblber itself, so where it is linked with libldap, it is linked with the liblber of that libldap too.
if (QORE_OPENLDAP_LINK_LIBS STREQUAL OpenLDAP_LIB_R)
    get_filename_component(_ldap_dir "${OpenLDAP_LIB_R}" DIRECTORY)
    find_library(OpenLDAP_LIB_LBER NAMES lber PATHS "${_ldap_dir}" NO_DEFAULT_PATH)
    find_library(OpenLDAP_LIB_LBER NAMES lber)
    if (NOT OpenLDAP_LIB_LBER)
        message(FATAL_ERROR "The liblber of OpenLDAP is required but not found")
    endif()
    message(STATUS "found lib ${OpenLDAP_LIB_LBER}")
    list(APPEND QORE_OPENLDAP_LINK_LIBS ${OpenLDAP_LIB_LBER})
    set(_ldap_check_lber ${APPLE})
endif()

# Check for C++11.
include(CheckCXXCompilerFlag)
CHECK_CXX_COMPILER_FLAG("-std=c++11" COMPILER_SUPPORTS_CXX11)
if(COMPILER_SUPPORTS_CXX11)
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -std=c++11")
else()
    message(FATAL_ERROR "The compiler ${CMAKE_CXX_COMPILER} has no C++11 support. Please use a different C++ compiler.")
endif()

check_cxx_compiler_flag(-fvisibility=hidden HAVE_GCC_VISIBILITY)

configure_file(${CMAKE_SOURCE_DIR}/cmake/config.h.cmake config.h)

set(CPP_SRC src/LdapReferrals.cpp src/openldap-module.cpp)
set(QPP_SRC src/QC_LdapClient.qpp)
set(module_name openldap)

set(QORE_DOX_TMPL_SRC
  docs/mainpage.doxygen.tmpl
  docs/getting-started.doxygen.tmpl
  docs/cookbook.doxygen.tmpl
  docs/sasl-guide.doxygen.tmpl
  docs/helper-modules.doxygen.tmpl
  docs/release-notes.doxygen.tmpl
)

qore_wrap_qpp_value(QPP_CPP_SRC METALIST QPP_META_SRC ${QPP_SRC})

add_library(${module_name} MODULE ${QPP_CPP_SRC} ${CPP_SRC})
target_include_directories(${module_name} PUBLIC
    ${OpenLDAP_INCLUDE_DIR}
    ${SASL2_INCLUDE_DIR}
    ${CMAKE_SOURCE_DIR}/src
)

if (DEFINED ENV{DOXYGEN_EXECUTABLE})
    set(DOXYGEN_EXECUTABLE $ENV{DOXYGEN_EXECUTABLE})
endif()

# Document the generated public API and guides, not private helper definitions
# in the generated implementation files alongside them.
set(MODULE_DOX_INPUT)
foreach(_ldap_dox_template IN LISTS QORE_DOX_TMPL_SRC)
    get_filename_component(_ldap_dox_name "${_ldap_dox_template}" NAME_WE)
    list(APPEND MODULE_DOX_INPUT "${CMAKE_BINARY_DIR}/${_ldap_dox_name}.dox")
endforeach()
foreach(_ldap_qpp_source IN LISTS QPP_SRC)
    get_filename_component(_ldap_qpp_name "${_ldap_qpp_source}" NAME_WE)
    list(APPEND MODULE_DOX_INPUT "${CMAKE_BINARY_DIR}/${_ldap_qpp_name}.dox.h")
endforeach()

qore_external_binary_module(${module_name} "${PROJECT_VERSION}" ${QORE_OPENLDAP_LINK_LIBS})
if (_ldap_check_lber)
    find_program(OTOOL_EXECUTABLE otool)
    if (NOT OTOOL_EXECUTABLE)
        message(FATAL_ERROR "otool is required but not found")
    endif()
    add_custom_command(TARGET ${module_name} POST_BUILD
        COMMAND "${CMAKE_COMMAND}" "-DMODULE=$<TARGET_FILE:${module_name}>" "-DLDAP_LIBRARY=${OpenLDAP_LIB_R}"
            "-DOTOOL=${OTOOL_EXECUTABLE}" -P "${CMAKE_SOURCE_DIR}/cmake/CheckLinkedLibraries.cmake"
        COMMENT "Checking that the module uses the same liblber as libldap"
        VERBATIM
    )
endif()

# Install user modules
qore_external_user_module("qlib/LdapHelper.qm" "")
qore_external_user_module("qlib/LdapConnectionPool.qm" "")
qore_external_user_module("qlib/LdapAsync.qm" "")
qore_external_user_module("qlib/LdifHelper.qm" "")
qore_external_user_module("qlib/LdapActiveDirectory.qm" "LdapHelper")
qore_external_user_module("qlib/LdapCli.qm" "")

if (COMMAND qore_binary_module_two_phase_docs)
    qore_binary_module_two_phase_docs(openldap
        "LdapHelper;LdapConnectionPool;LdapAsync;LdifHelper;LdapActiveDirectory;LdapCli")
endif()

# Install bin scripts
install(PROGRAMS
    bin/qldapadd
    bin/qldapcompare
    bin/qldapdelete
    bin/qldapmodify
    bin/qldappasswd
    bin/qldapsearch
    bin/qldapwhoami
    DESTINATION bin
)

# Install man pages for CLI tools
install(FILES
    debian/man/qldapadd.1
    debian/man/qldapcompare.1
    debian/man/qldapdelete.1
    debian/man/qldapmodify.1
    debian/man/qldappasswd.1
    debian/man/qldapsearch.1
    debian/man/qldapwhoami.1
    DESTINATION ${CMAKE_INSTALL_MANDIR}/man1
)

qore_dist("${PROJECT_VERSION}")

# install qpp metadata files
if (COMMAND qore_install_qpp_metadata)
    qore_install_qpp_metadata(${module_name} ${QPP_META_SRC})
else()
    install(FILES ${QPP_META_SRC}
            DESTINATION ${CMAKE_INSTALL_DATADIR}/qore/metadata)
endif()

qore_config_info()

if (DOXYGEN_FOUND)
    qore_wrap_dox(QORE_DOX_SRC ${QORE_DOX_TMPL_SRC})
    add_custom_target(QORE_MOD_DOX_FILES DEPENDS ${QORE_DOX_SRC})
    add_dependencies(docs-module QORE_MOD_DOX_FILES)
    if (QORE_OPENLDAP_STRICT_DOCS)
        file(GLOB _ldap_user_doxyfiles "${CMAKE_BINARY_DIR}/doxygen/Doxyfile.*")
        set(_ldap_doxyfiles "${CMAKE_BINARY_DIR}/Doxyfile" ${_ldap_user_doxyfiles})
        if (TARGET docs-module-final)
            list(APPEND _ldap_doxyfiles "${CMAKE_BINARY_DIR}/Doxyfile.final")
        endif()
        foreach(_ldap_doxyfile IN LISTS _ldap_doxyfiles)
            file(APPEND "${_ldap_doxyfile}" "\nWARN_AS_ERROR = FAIL_ON_WARNINGS\n")
        endforeach()
    endif()
endif()
