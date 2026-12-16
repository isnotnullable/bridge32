-- a float loop with a C runtime math function
local v = 0.0 for i = 1, 400000 do v = v + math.sqrt(i) * 0.5 end
return string.format('%.3f', v)
