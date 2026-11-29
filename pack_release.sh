#!/bin/bash

if [[ "$1" == "" ]]; then
    echo "Syntax: $0 <tag name>"
    exit 1
fi

TAG=$1

git archive --format=tar.gz --prefix=libgme-$TAG/  -o libgme-$TAG-src.tar.gz $TAG
git archive --format=zip --prefix=libgme-$TAG/  -o libgme-$TAG-src.zip $TAG

exit 0
