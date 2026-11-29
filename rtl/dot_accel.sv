module dot_accel #(
    parameter int unsigned TILE_SIZE = 16
) (
    input  logic        clk,
    input  logic        rst_n,
    input  logic        job_valid,
    input  logic        job_pingpong,
    input  logic [15:0] job_len,
    output logic        job_ready,

    output logic        mem_req_valid,
    input  logic        mem_req_ready,
    output logic [15:0] mem_req_base,
    output logic [7:0]  mem_req_count,
    input  logic        mem_rsp_valid,
    input  logic [7:0]  mem_rsp_a,
    input  logic [7:0]  mem_rsp_b,

    output logic               result_valid,
    input  logic               result_ready,
    output logic signed [31:0] result_value,
    output logic [31:0]         cycles,
    output logic [31:0]         mac_cycles,
    output logic [31:0]         wait_cycles,
    output logic [31:0]         overlap_cycles
);
    localparam int INDEX_WIDTH = TILE_SIZE <= 1 ? 1 : $clog2(TILE_SIZE);

    logic busy, pingpong;
    logic [15:0] length, next_base, remaining;
    logic burst_pending;
    logic load_bank, compute_bank;
    logic [7:0] load_offset, compute_offset;
    logic [1:0] bank_full;
    logic [7:0] bank_count [2];
    logic signed [7:0] bank_a [2][TILE_SIZE];
    logic signed [7:0] bank_b [2][TILE_SIZE];

    logic receiving, computing;
    logic signed [15:0] product;
    logic signed [31:0] accumulator, next_sum;

    initial begin
        assert (TILE_SIZE >= 1 && TILE_SIZE <= 255)
            else $fatal(1, "TILE_SIZE must be in [1, 255]");
    end

    assign job_ready = rst_n && !busy && !result_valid;
    assign remaining = length - next_base;
    assign mem_req_valid = rst_n && busy && !burst_pending &&
                           !bank_full[load_bank] && remaining != 0;
    assign mem_req_base = next_base;
    assign mem_req_count = remaining > 16'(TILE_SIZE) ? 8'(TILE_SIZE) : 8'(remaining);
    assign receiving = burst_pending && mem_rsp_valid;
    assign computing = busy && bank_full[compute_bank];
    assign product = bank_a[compute_bank][INDEX_WIDTH'(compute_offset)] *
                     bank_b[compute_bank][INDEX_WIDTH'(compute_offset)];
    assign next_sum = accumulator + $signed({{16{product[15]}}, product});

    always_ff @(posedge clk) begin
        if (!rst_n) begin
            busy           <= 1'b0;
            pingpong       <= 1'b0;
            length         <= '0;
            next_base      <= '0;
            burst_pending  <= 1'b0;
            load_bank      <= 1'b0;
            compute_bank   <= 1'b0;
            load_offset    <= '0;
            compute_offset <= '0;
            bank_full      <= '0;
            bank_count[0]  <= '0;
            bank_count[1]  <= '0;
            accumulator    <= '0;
            result_valid   <= 1'b0;
            result_value   <= '0;
            cycles         <= '0;
            mac_cycles     <= '0;
            wait_cycles    <= '0;
            overlap_cycles <= '0;
        end else if (job_valid && job_ready) begin
            busy           <= job_len != 0;
            pingpong       <= job_pingpong;
            length         <= job_len;
            next_base      <= '0;
            load_bank      <= 1'b0;
            compute_bank   <= 1'b0;
            load_offset    <= '0;
            compute_offset <= '0;
            accumulator    <= '0;
            result_valid   <= job_len == 0;
            result_value   <= '0;
            cycles         <= '0;
            mac_cycles     <= '0;
            wait_cycles    <= '0;
            overlap_cycles <= '0;
        end else if (busy) begin
            cycles <= cycles + 32'd1;
            if (!computing)
                wait_cycles <= wait_cycles + 32'd1;
            if (computing && receiving)
                overlap_cycles <= overlap_cycles + 32'd1;

            // A request reserves the current load bank until the final beat.
            if (mem_req_valid && mem_req_ready) begin
                burst_pending         <= 1'b1;
                bank_count[load_bank] <= mem_req_count;
                next_base             <= next_base + {8'd0, mem_req_count};
            end
            if (receiving) begin
                bank_a[load_bank][INDEX_WIDTH'(load_offset)] <= $signed(mem_rsp_a);
                bank_b[load_bank][INDEX_WIDTH'(load_offset)] <= $signed(mem_rsp_b);
                if (load_offset + 8'd1 == bank_count[load_bank]) begin
                    burst_pending       <= 1'b0;
                    bank_full[load_bank] <= 1'b1;
                    load_offset         <= '0;
                    load_bank           <= load_bank ^ pingpong;
                end else begin
                    load_offset <= load_offset + 8'd1;
                end
            end

            // Consume tiles in request order even if the next bank is already full.
            if (computing) begin
                accumulator <= next_sum;
                mac_cycles  <= mac_cycles + 32'd1;
                if (compute_offset + 8'd1 == bank_count[compute_bank]) begin
                    bank_full[compute_bank] <= 1'b0;
                    compute_offset         <= '0;
                    compute_bank           <= compute_bank ^ pingpong;
                end else begin
                    compute_offset <= compute_offset + 8'd1;
                end
                if (mac_cycles + 32'd1 == {16'd0, length}) begin
                    busy         <= 1'b0;
                    result_valid <= 1'b1;
                    result_value <= next_sum;
                end
            end
        end else if (result_valid && result_ready) begin
            result_valid <= 1'b0;
        end
    end

    assert property (@(posedge clk) disable iff (!rst_n)
        mem_req_valid && !mem_req_ready |=>
            mem_req_valid && $stable({mem_req_base, mem_req_count}));

    assert property (@(posedge clk) disable iff (!rst_n)
        receiving && computing |-> pingpong && load_bank != compute_bank);

    assert property (@(posedge clk) disable iff (!rst_n)
        result_valid && !result_ready |=> result_valid &&
            $stable({result_value, cycles, mac_cycles, wait_cycles, overlap_cycles}));
endmodule
