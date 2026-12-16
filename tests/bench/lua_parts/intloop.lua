-- an integer loop: 64-bit arithmetic and a division
local v = 0 for i = 1, 3000000 do v = (v + i * 7) % 1000003 end
return tostring(v)
