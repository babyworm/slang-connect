# Point relative Markdown links that leave a shipped doc tree at GitHub.
#
# Usage (relative directories are taken against the current directory):
#   cmake -DDOC_ROOT=<dir> -DSOURCE_ROOT=<repo checkout> \
#         [-DREPO_PREFIX=<repo subdir that DOC_ROOT mirrors>] \
#         -DBASE_URL=https://github.com/babyworm/svlens/blob/vX.Y.Z \
#         -P packaging/rewrite-doc-links.cmake
#
# Each DOC_ROOT/<rel>.md is the shipped copy of SOURCE_ROOT/<REPO_PREFIX>/<rel>.md
# (REPO_PREFIX is empty for the release archive, which mirrors the repository
# layout, and "docs" for `cmake --install`, which flattens docs/ into
# share/doc/svlens). A relative link whose target is not shipped under
# DOC_ROOT is rewritten to BASE_URL/<repo path> (with a notice when the
# target is also missing from SOURCE_ROOT).
# URLs, in-page anchors, and links that resolve inside DOC_ROOT are kept, so
# running the script twice changes nothing. Used by scripts/package-release.sh
# and the install rules in CMakeLists.txt.
cmake_minimum_required(VERSION 3.20)

foreach(_var DOC_ROOT SOURCE_ROOT BASE_URL)
    if(NOT DEFINED ${_var} OR "${${_var}}" STREQUAL "")
        message(FATAL_ERROR "rewrite-doc-links: -D${_var}=... is required")
    endif()
endforeach()
# file(GLOB_RECURSE ... RELATIVE) matches nothing for a relative DOC_ROOT, so
# resolve both roots against the working directory (CMAKE_CURRENT_SOURCE_DIR
# in -P mode) before globbing.
get_filename_component(DOC_ROOT "${DOC_ROOT}" ABSOLUTE)
get_filename_component(SOURCE_ROOT "${SOURCE_ROOT}" ABSOLUTE)
if(NOT IS_DIRECTORY "${DOC_ROOT}")
    message(FATAL_ERROR "rewrite-doc-links: DOC_ROOT is not a directory: ${DOC_ROOT}")
endif()
if(NOT DEFINED REPO_PREFIX)
    set(REPO_PREFIX "")
endif()

file(GLOB_RECURSE _md_files LIST_DIRECTORIES false RELATIVE "${DOC_ROOT}" "${DOC_ROOT}/*.md")
# Every caller ships Markdown; finding none means a wrong DOC_ROOT, and
# exiting 0 would leave the shipped links unchecked.
if(NOT _md_files)
    message(FATAL_ERROR "rewrite-doc-links: no .md files under DOC_ROOT: ${DOC_ROOT}")
endif()
foreach(_rel IN LISTS _md_files)
    set(_md "${DOC_ROOT}/${_rel}")
    get_filename_component(_rel_dir "${_rel}" DIRECTORY)
    set(_doc_dir "${DOC_ROOT}")
    if(NOT _rel_dir STREQUAL "")
        set(_doc_dir "${DOC_ROOT}/${_rel_dir}")
    endif()
    set(_repo_dir "${REPO_PREFIX}")
    if(NOT _rel_dir STREQUAL "")
        if(_repo_dir STREQUAL "")
            set(_repo_dir "${_rel_dir}")
        else()
            set(_repo_dir "${_repo_dir}/${_rel_dir}")
        endif()
    endif()

    file(READ "${_md}" _rest)
    set(_out "")
    set(_changed FALSE)
    while(_rest MATCHES "\\]\\(([^)\n]*)\\)")
        set(_match "${CMAKE_MATCH_0}")
        set(_target "${CMAKE_MATCH_1}")
        string(FIND "${_rest}" "${_match}" _pos)
        string(LENGTH "${_match}" _len)
        string(SUBSTRING "${_rest}" 0 ${_pos} _before)
        math(EXPR _after_pos "${_pos} + ${_len}")
        string(SUBSTRING "${_rest}" ${_after_pos} -1 _rest)

        # Split "<path>[#fragment][ \"title\"]".
        set(_path "${_target}")
        set(_suffix "")
        if(_target MATCHES "^([^ #]*)([ #].*)$")
            set(_path "${CMAKE_MATCH_1}")
            set(_suffix "${CMAKE_MATCH_2}")
        endif()

        set(_replacement "${_match}")
        if(NOT _path STREQUAL ""
                AND NOT _path MATCHES "^[A-Za-z][A-Za-z0-9+.-]*:"
                AND NOT _path MATCHES "^[/<]"
                AND NOT EXISTS "${_doc_dir}/${_path}")
            if(_repo_dir STREQUAL "")
                set(_joined "${_path}")
            else()
                set(_joined "${_repo_dir}/${_path}")
            endif()
            cmake_path(SET _repo_path NORMALIZE "${_joined}")
            if(_repo_path MATCHES "^\\.\\.(/|$)")
                message(WARNING "rewrite-doc-links: ${_rel}: link leaves the repository: ${_path}")
            else()
                # A partial source tree (e.g. a Docker build context without
                # .github/) still gets the URL; say so in case of a typo.
                if(NOT EXISTS "${SOURCE_ROOT}/${_repo_path}")
                    message(NOTICE "rewrite-doc-links: ${_rel}: ${_repo_path} is not in "
                        "${SOURCE_ROOT}; linking ${BASE_URL}/${_repo_path} anyway")
                endif()
                set(_replacement "](${BASE_URL}/${_repo_path}${_suffix})")
                set(_changed TRUE)
            endif()
        endif()
        string(APPEND _out "${_before}${_replacement}")
    endwhile()
    string(APPEND _out "${_rest}")

    if(_changed)
        file(WRITE "${_md}" "${_out}")
    endif()
endforeach()
