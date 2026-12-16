-- string formatting
local t = {} for i = 1, 20000 do t[i] = string.format('%05d:%s', (i * 7919) % 20011, tostring(i / 3)) end
return tostring(#t)
