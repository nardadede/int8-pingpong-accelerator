// Signed INT32 -> INT8, scale32, input zero point 0.
module requantize (
    input  logic signed [31:0] value,
    input  logic signed [31:0] multiplier,
    input  logic [7:0]         shift,
    input  logic signed [7:0]  zero_point,
    input  logic               double_round,
    output logic signed [7:0]  result,
    output logic               error
);
    localparam logic signed [63:0] HALF_31 = 64'sd1073741824;
    logic signed [63:0] widened, bound, rounding, scaled, shifted_with_zero;

    always_comb begin
        widened = 64'(value);
        bound = '0;
        rounding = '0;
        scaled = '0;
        shifted_with_zero = '0;
        result = '0;
        error = multiplier < 0 || shift < 2 || shift > 62;
        if (!error) begin
            bound = 64'sd1 <<< (shift - 8'd1);
            error = widened < -bound || widened >= bound;
            if (!error) begin
                rounding = bound;
                if (double_round && shift > 31)
                    rounding += value < 0 ? -HALF_31 : HALF_31;
                scaled = (widened * 64'(multiplier) + rounding) >>> shift;
                shifted_with_zero = scaled + 64'(zero_point);
                if (shifted_with_zero > 64'sd127)
                    result = 8'sd127;
                else if (shifted_with_zero < -64'sd128)
                    result = 8'sh80;
                else
                    result = shifted_with_zero[7:0];
            end
        end
    end
endmodule
