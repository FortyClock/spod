// Автор: Марк Пархоменко
// Дата: 19.11.2026

#include <stdio.h>
#include <mpi.h>

int main(int argc, char **argv)
{
    int rank;
    int process_count;

    MPI_Init(&argc, &argv);

    MPI_Comm_rank(MPI_COMM_WORLD, &rank);
    MPI_Comm_size(MPI_COMM_WORLD, &process_count);

    MPI_Comm cart;

    int N;

    if (rank == 0)
    {
        N = 2;
    }

    MPI_Bcast(&N, 1, MPI_INT, 0, MPI_COMM_WORLD);

    enum { GRID_DEMENSIONS = 2};
    const int dims[GRID_DEMENSIONS] = {N, process_count / N};
    const int periods[GRID_DEMENSIONS] = {0,0};
    MPI_Cart_create(MPI_COMM_WORLD, GRID_DEMENSIONS, dims, periods, 0, &cart);
    

    int cart_rank;
    MPI_Comm_rank(cart, &cart_rank);

    int coords[GRID_DEMENSIONS];
    MPI_Cart_coords(cart, cart_rank, GRID_DEMENSIONS, &coords[0]);

    printf("cart_rank %d coords: {%d, %d}\n",
        cart_rank, coords[0], coords[1]);
    MPI_Comm_free(&cart);
    MPI_Finalize();


}