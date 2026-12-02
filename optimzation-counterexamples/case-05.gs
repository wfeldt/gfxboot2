# ok
/foo 10 def
foo
/foo 20 def
foo

# bad
/bar 100 def
bar
/b "ar" add 200 def
bar

"p stack" debugcmd
