# bash completion for confctl                              -*- shell-script -*-
#
# Completes what the config itself holds: the setting paths and blocks of
# the application's file (or the FILE after --APP), current values after
# set/mod PATH, and the applications, actions and options.  confctl works
# the candidates out itself (confctl __complete), so every application and
# plugin is covered.
#
#   source <(confctl --bash-completion)                     # in ~/.bashrc
#   confctl --bash-completion > ~/.local/share/bash-completion/completions/confctl

_confctl() {
    local cmd=${1/#\~/$HOME} out mode
    out=$("$cmd" __complete "${COMP_LINE:0:COMP_POINT}" "$2" 2>/dev/null) || return
    mode=${out%%$'\n'*}
    COMPREPLY=()
    [[ $out == *$'\n'* ]] && mapfile -t COMPREPLY <<< "${out#*$'\n'}"
    [[ $mode == *nospace* ]] && compopt -o nospace 2>/dev/null
    if [[ $mode == *files* ]]; then
        compopt -o filenames 2>/dev/null
        mapfile -t -O "${#COMPREPLY[@]}" COMPREPLY < <(compgen -f -- "$2")
    elif [[ $mode == *dirs* ]]; then
        compopt -o filenames 2>/dev/null
        mapfile -t -O "${#COMPREPLY[@]}" COMPREPLY < <(compgen -d -- "$2")
    fi
}
complete -F _confctl confctl
