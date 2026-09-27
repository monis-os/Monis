# A small demo script for msh: run it with  sh demo.sh
echo "Hello from a shell script running on Monis!"
uname -a
echo
echo "Creating a directory and a few files..."
mkdir -p /tmp/demo
echo "apple" > /tmp/demo/fruits.txt
echo "banana" >> /tmp/demo/fruits.txt
echo "cherry" >> /tmp/demo/fruits.txt
ls -l /tmp/demo
echo
echo "Counting lines through a pipe:"
cat /tmp/demo/fruits.txt | wc -l
echo
echo "Searching for 'an':"
grep an /tmp/demo/fruits.txt
echo
false || echo "false failed, so || ran this (status was $?)"
true && echo "true succeeded, so && ran this"
rm -r /tmp/demo
echo "Done."
