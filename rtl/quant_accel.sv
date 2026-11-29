module quant_accel (
    input  logic        clk,
    input  logic        rst_n,
    input  logic        reg_write,
    input  logic [7:0]  reg_addr,
    input  logic [31:0] reg_wdata,
    output logic [31:0] reg_rdata,

    output logic        mem_req_valid,
    input  logic        mem_req_ready,
    output logic [31:0] mem_req_a,
    output logic [31:0] mem_req_b,
    output logic [7:0]  mem_req_count,
    input  logic        mem_rsp_valid,
    input  logic [31:0] mem_rsp_a,
    input  logic [31:0] mem_rsp_b,

    output logic        mem_wr_valid,
    input  logic        mem_wr_ready,
    output logic [31:0] mem_wr_addr,
    output logic [7:0]  mem_wr_data
);
    localparam logic [7:0] CONTROL = 8'h00, STATUS = 8'h04,
        SRC_A = 8'h08, SRC_B = 8'h0c, DST = 8'h10, SHAPE = 8'h14,
        STRIDE = 8'h18, MULTIPLIER = 8'h1c, QUANT = 8'h20, CYCLES = 8'h24,
        COMPUTE = 8'h28, WAIT_CYCLES = 8'h2c, OVERLAP = 8'h30, ROWS_WRITTEN = 8'h34;

    typedef enum logic [1:0] {IDLE, START_ROW, RUN_ROW, WRITE_ROW} state_t;
    state_t state;
    logic done, error, pingpong, double_round;
    logic [15:0] rows, length, rows_written;
    logic [31:0] src_a, src_b, dst, stride, row_offset;
    logic signed [31:0] multiplier;
    logic [7:0] shift;
    logic signed [7:0] zero_point;
    logic [31:0] cycles, compute_cycles, wait_cycles, overlap_cycles;

    logic [47:0] last_offset;
    logic [48:0] last_a, last_b;
    logic [32:0] last_dst;
    logic aliases_input, configuration_invalid;

    logic dot_ready, dot_valid, dot_take, dot_start;
    logic [15:0] dot_base;
    logic signed [31:0] dot_value;
    logic [31:0] dot_cycles, dot_compute, dot_wait, dot_overlap;
    logic signed [7:0] quantized, written_byte;
    logic quant_error;

    assign last_offset = (48'(rows) - 48'd1) * 48'(stride) + 48'(length) - 48'd1;
    assign last_a = 49'(src_a) + {1'b0, last_offset};
    assign last_b = 49'(src_b) + {1'b0, last_offset};
    assign last_dst = 33'(dst) + 33'(rows) - 33'd1;
    assign aliases_input = (49'(dst) <= last_a && 49'(src_a) <= 49'(last_dst)) ||
                           (49'(dst) <= last_b && 49'(src_b) <= 49'(last_dst));
    assign configuration_invalid = rows == 0 || length == 0 || stride < 32'(length) ||
                                   multiplier < 0 || shift < 2 || shift > 62 ||
                                   last_a > 49'hffffffff || last_b > 49'hffffffff ||
                                   last_dst > 33'hffffffff || aliases_input;

    assign dot_start = state == START_ROW;
    assign dot_take = state == RUN_ROW;
    assign mem_req_a = src_a + row_offset + 32'(dot_base);
    assign mem_req_b = src_b + row_offset + 32'(dot_base);
    assign mem_wr_valid = rst_n && state == WRITE_ROW;
    assign mem_wr_addr = dst + 32'(rows_written);
    assign mem_wr_data = written_byte;

    dot_accel #(.TILE_SIZE(16), .LANES(4)) dot (
        .clk, .rst_n, .job_valid(dot_start), .job_pingpong(pingpong),
        .job_len(length), .job_ready(dot_ready),
        .mem_req_valid, .mem_req_ready, .mem_req_base(dot_base), .mem_req_count,
        .mem_rsp_valid, .mem_rsp_a, .mem_rsp_b,
        .result_valid(dot_valid), .result_ready(dot_take), .result_value(dot_value),
        .cycles(dot_cycles), .mac_cycles(dot_compute), .wait_cycles(dot_wait),
        .overlap_cycles(dot_overlap)
    );

    requantize scale (
        .value(dot_value), .multiplier, .shift, .zero_point, .double_round,
        .result(quantized), .error(quant_error)
    );

    always_comb begin
        case (reg_addr)
            STATUS:       reg_rdata = {29'd0, error, done, state != IDLE};
            CYCLES:       reg_rdata = cycles;
            COMPUTE:      reg_rdata = compute_cycles;
            WAIT_CYCLES:  reg_rdata = wait_cycles;
            OVERLAP:      reg_rdata = overlap_cycles;
            ROWS_WRITTEN: reg_rdata = {16'd0, rows_written};
            default:      reg_rdata = '0;
        endcase
    end

    always_ff @(posedge clk) begin
        if (!rst_n) begin
            state          <= IDLE;
            done           <= 1'b0;
            error          <= 1'b0;
            pingpong       <= 1'b0;
            double_round   <= 1'b0;
            rows           <= '0;
            length         <= '0;
            rows_written   <= '0;
            src_a          <= '0;
            src_b          <= '0;
            dst            <= '0;
            stride         <= '0;
            row_offset     <= '0;
            multiplier     <= '0;
            shift          <= '0;
            zero_point     <= '0;
            cycles         <= '0;
            compute_cycles <= '0;
            wait_cycles    <= '0;
            overlap_cycles <= '0;
            written_byte   <= '0;
        end else if (state == IDLE) begin
            if (reg_write) begin
                case (reg_addr)
                    CONTROL: if (reg_wdata[0]) begin
                        pingpong       <= reg_wdata[1];
                        double_round   <= reg_wdata[2];
                        rows_written   <= '0;
                        row_offset     <= '0;
                        cycles         <= '0;
                        compute_cycles <= '0;
                        wait_cycles    <= '0;
                        overlap_cycles <= '0;
                        done           <= configuration_invalid;
                        error          <= configuration_invalid;
                        if (!configuration_invalid)
                            state <= START_ROW;
                    end
                    SRC_A: src_a <= reg_wdata;
                    SRC_B: src_b <= reg_wdata;
                    DST: dst <= reg_wdata;
                    SHAPE: {rows, length} <= reg_wdata;
                    STRIDE: stride <= reg_wdata;
                    MULTIPLIER: multiplier <= $signed(reg_wdata);
                    QUANT: {zero_point, shift} <= reg_wdata[15:0];
                    default: begin end
                endcase
            end
        end else begin
            cycles <= cycles + 32'd1;
            case (state)
                START_ROW: if (dot_ready)
                    state <= RUN_ROW;
                RUN_ROW: if (dot_valid) begin
                    compute_cycles <= compute_cycles + dot_compute;
                    wait_cycles    <= wait_cycles + dot_wait;
                    overlap_cycles <= overlap_cycles + dot_overlap;
                    if (quant_error) begin
                        done  <= 1'b1;
                        error <= 1'b1;
                        state <= IDLE;
                    end else begin
                        written_byte <= quantized;
                        state        <= WRITE_ROW;
                    end
                end
                WRITE_ROW: if (mem_wr_ready) begin
                    rows_written <= rows_written + 16'd1;
                    if (rows_written + 16'd1 == rows) begin
                        done  <= 1'b1;
                        state <= IDLE;
                    end else begin
                        row_offset <= row_offset + stride;
                        state      <= START_ROW;
                    end
                end
                default: state <= IDLE;
            endcase
        end
    end

    assert property (@(posedge clk) disable iff (!rst_n)
        mem_wr_valid && !mem_wr_ready |=> mem_wr_valid &&
            $stable({mem_wr_addr, mem_wr_data}));
    assert property (@(posedge clk) disable iff (!rst_n)
        mem_req_valid && !mem_req_ready |=>
            mem_req_valid && $stable({mem_req_a, mem_req_b, mem_req_count}));
    assert property (@(posedge clk) disable iff (!rst_n)
        dot_valid |-> dot_cycles == dot_compute + dot_wait);
endmodule
